// Input for a UWP game: events arrive on the CoreWindow's window procedure (game UI thread)
// and are queued for the render thread, where ImGui consumes them. GetAsyncKeyState polling
// stays as a fallback in case the window procedure never sees a given kind of input.
#include "menu.h"
#include "state.h"
#include "corewindow.h"
#include "modules.h"
#include "imgui.h"
#include <windowsx.h>
#include <cstdarg>
#include <algorithm>
#include <cstdio>
#include <mutex>
#include <vector>

namespace
{
    enum class Ev { Pos, Delta, Button, Wheel, Key, Char, Toggle, Bind, ModuleKey };
    struct Event
    {
        Ev type;
        int a = 0;
        float x = 0, y = 0;
        bool down = false;
    };

    std::mutex s_mutex;
    std::vector<Event> s_events;
    std::atomic<bool> s_sawKeys = false, s_sawMouse = false;
    std::atomic<ULONGLONG> s_lastMouseMsg = 0;
    bool s_pollWasDown = false;
    ULONGLONG s_lastToggle = 0;
    bool s_virtualActive = false;
    float s_virtualX = 0, s_virtualY = 0;

#ifdef CLAWZ_DEV
    // Dev: logs left-button transitions per source (double-toggle hunt).
    void TraceLeft(const char* src, uint32_t frame, bool left)
    {
        static std::atomic<int> last = -1;
        if (last.exchange(left) != static_cast<int>(left))
            Log("btn: %s left=%d frame=%u tid=%lu t=%llu", src, left, frame, GetCurrentThreadId(), GetTickCount64());
    }
#else
    void TraceLeft(const char*, uint32_t, bool) {}
#endif

    void Push(Event e)
    {
        std::lock_guard lock(s_mutex);
        s_events.push_back(e);
    }

    int NormalizeVk(WPARAM wp, LPARAM lp)
    {
        int vk = static_cast<int>(wp);
        UINT scan = (lp >> 16) & 0xFF;
        bool ext = (lp >> 24) & 1;
        if (vk == VK_SHIFT) return scan == 0x36 ? VK_RSHIFT : VK_LSHIFT;
        if (vk == VK_CONTROL) return ext ? VK_RCONTROL : VK_LCONTROL;
        if (vk == VK_MENU) return ext ? VK_RMENU : VK_LMENU;
        return vk;
    }

    // Mouse position for ImGui; while the menu is scaled (Menu size), mapped into its unscaled space.
    void AddMousePos(ImGuiIO& io, float x, float y)
    {
        const float s = State::menuScale;
        if (State::open && s != 1.f)
        {
            const float cx = State::menuCenterX, cy = State::menuCenterY;
            x = cx + (x - cx) / s;
            y = cy + (y - cy) / s;
        }
        io.AddMousePosEvent(x, y);
    }

    ImGuiKey ToImGuiKey(int vk)
    {
        if (vk >= 'A' && vk <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (vk - 'A'));
        if (vk >= '0' && vk <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (vk - '0'));
        switch (vk)
        {
        case VK_TAB: return ImGuiKey_Tab;
        case VK_LEFT: return ImGuiKey_LeftArrow;
        case VK_RIGHT: return ImGuiKey_RightArrow;
        case VK_UP: return ImGuiKey_UpArrow;
        case VK_DOWN: return ImGuiKey_DownArrow;
        case VK_HOME: return ImGuiKey_Home;
        case VK_END: return ImGuiKey_End;
        case VK_DELETE: return ImGuiKey_Delete;
        case VK_BACK: return ImGuiKey_Backspace;
        case VK_RETURN: return ImGuiKey_Enter;
        case VK_ESCAPE: return ImGuiKey_Escape;
        case VK_SPACE: return ImGuiKey_Space;
        case VK_LCONTROL: return ImGuiKey_LeftCtrl;
        case VK_RCONTROL: return ImGuiKey_RightCtrl;
        case VK_LSHIFT: return ImGuiKey_LeftShift;
        case VK_RSHIFT: return ImGuiKey_RightShift;
        }
        return ImGuiKey_None;
    }

    void LogOnce(std::atomic<bool>& flag, const char* what)
    {
        if (!flag.exchange(true)) Log("input: first %s message received", what);
    }
    std::atomic<bool> s_logKey, s_logMouse, s_logPointer, s_logRawMouse, s_logRawKey;

    bool s_down[256] = {}; // window thread only

    // One click reaches us through up to three paths (window messages, CoreWindow events, the game's
    // input handlers), on different threads and sometimes out of order. Replaying an older frame after
    // a newer one turns one click into two (down, up, down, up), so only newer frames are used.
    std::mutex s_frameMutex;
    uint32_t s_lastFrame = 0;
    int s_dropLogs = 0;

    // The frame filter is not enough: the same click can also come through a second path under *different*
    // frame ids (trace 2026-12-05: WM_POINTER down/up 173809/173811, then WinRT down/up 173812/173813, all in
    // one 16 ms tick), which toggled a module on and straight off. Buttons are therefore merged here: a press
    // from another source within 100 ms of the last accepted press is the same click and is dropped, and only
    // real up/down changes reach ImGui. Fast double-clicks from one source still pass.
    struct ButtonState
    {
        bool down = false;
        int pressSource = -1;
        ULONGLONG pressTime = 0;
    };
    ButtonState s_buttons[3];

    void ReportButton(int source, int button, bool down) // caller holds s_frameMutex
    {
        ButtonState& b = s_buttons[button];
        if (down == b.down) return;
        const ULONGLONG now = GetTickCount64();
        if (down)
        {
            if (b.pressSource >= 0 && b.pressSource != source && now - b.pressTime < 100)
            {
#ifdef CLAWZ_DEV
                Log("btn: dropped duplicate press of button %d from source %d (%llu ms after source %d)", button, source,
                    now - b.pressTime, b.pressSource);
#endif
                return;
            }
            b.pressSource = source;
            b.pressTime = now;
        }
        b.down = down;
        Push({Ev::Button, button, 0, 0, down});
    }

    // Raw input carries no WM_CHAR, so turn printable keys into characters ourselves.
    int CharFor(int vk)
    {
        bool shift = s_down[VK_LSHIFT] || s_down[VK_RSHIFT];
        if (vk >= 'A' && vk <= 'Z') return shift ? vk : vk + 32;
        if (vk >= '0' && vk <= '9' && !shift) return vk;
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return '0' + (vk - VK_NUMPAD0);
        switch (vk)
        {
        case VK_SPACE: return ' ';
        case VK_OEM_MINUS: return shift ? '_' : '-';
        case VK_OEM_PERIOD: return '.';
        }
        return 0;
    }

    // Shared by WM_KEYDOWN/UP and raw keyboard input. Returns true to keep the key from the game.
    bool OnKey(int vk, bool down, bool repeat, bool wantChar)
    {
        const bool open = State::open;
        if (vk > 0 && vk < 256) State::keyDown[vk] = down; // keystrokes HUD
        if (!down)
        {
            if (open) Push({Ev::Key, vk, 0, 0, false});
            return false; // releases always reach the game
        }
        if (State::bindingKey)
        {
            if (!repeat) Push({Ev::Bind, vk});
            return true;
        }
        if (!repeat && vk == State::menuKey && !State::textInput && State::MenuKeyWorks())
        {
            Push({Ev::Toggle});
            return true;
        }
        if (vk == VK_F11 && State::fullscreenKey) // Fullscreen module: works in-world, in menus and with Clawz open
        {
            if (!repeat) CoreWindowInput::RequestFullscreenToggle();
            return true;
        }
        if (!open)
        {
            if (!repeat) Push({Ev::ModuleKey, vk}); // module keybinds; the game still gets the key
            return false;
        }
        if (!repeat && vk == VK_ESCAPE && !State::textInput && !State::escapeInMenu)
        {
            Push({Ev::Toggle});
            return true;
        }
        Push({Ev::Key, vk, 0, 0, true});
        if (wantChar)
            if (int c = CharFor(vk)) Push({Ev::Char, c});
        return true;
    }
}

namespace Input
{
    bool Key(int vk, bool down, bool repeat)
    {
        s_sawKeys = true;
        if (vk > 0 && vk < 256) s_down[vk] = down;
        return OnKey(vk, down, repeat, false); // characters come from CharacterReceived
    }

    bool Char(int c)
    {
        if (!State::open || c < 32 || c == 127) return State::open;
        Push({Ev::Char, c});
        return true;
    }

    bool NewPointerFrame(uint32_t frame)
    {
        if (!frame) return true;
        std::lock_guard lock(s_frameMutex);
        if (s_lastFrame && static_cast<int32_t>(frame - s_lastFrame) <= 0)
        {
            if (frame != s_lastFrame && s_dropLogs < 5)
            {
                ++s_dropLogs;
                Log("input: dropped stale pointer frame %u (latest %u)", frame, s_lastFrame);
            }
            return false;
        }
        s_lastFrame = frame;
        return true;
    }

    bool Pointer(float x, float y, bool left, bool right, bool middle, uint32_t frame, int source)
    {
        s_sawMouse = true;
        s_lastMouseMsg = GetTickCount64();
        if (!State::open || !Input::NewPointerFrame(frame)) return false;
        TraceLeft(source == 1 ? "corewindow" : "gamehooks", frame, left);
        Push({Ev::Pos, 0, x, y});
        std::lock_guard lock(s_frameMutex);
        ReportButton(source, 0, left);
        ReportButton(source, 1, right);
        ReportButton(source, 2, middle);
        return true;
    }

    // Wheel notches are de-duplicated by exact frame id, not by "newer than the last frame": a notch is its
    // own pointer frame and often arrives just after a newer move frame from another source, and dropping it
    // as stale lost the scroll (the grid barely scrolled while the mouse moved).
    void Wheel(float delta, uint32_t frame)
    {
        if (!State::open) return;
        if (frame)
        {
            static uint32_t seen[32] = {};
            static size_t next = 0;
            std::lock_guard lock(s_frameMutex);
            for (uint32_t f : seen)
                if (f == frame) return;
            seen[next++ % 32] = frame;
        }
#ifdef CLAWZ_DEV
        static int traced = 0;
        if (traced < 40) ++traced, Log("wheel: %.2f frame=%u tid=%lu t=%llu", delta, frame, GetCurrentThreadId(), GetTickCount64());
#endif
        Push({Ev::Wheel, 0, delta});
    }

    void MouseDelta(int dx, int dy)
    {
        if (State::open && State::virtualCursor) Push({Ev::Delta, 0, static_cast<float>(dx), static_cast<float>(dy)});
    }
}

void Log(const char* fmt, ...); // shared/src/core/log.cpp

namespace Menu
{
    bool IsOpen() { return State::open; }

    bool HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        const bool open = State::open;
        switch (msg)
        {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            s_sawKeys = true;
            LogOnce(s_logKey, "keyboard");
            return OnKey(NormalizeVk(wp, lp), true, (lp >> 30) & 1, false); // WM_CHAR follows
        case WM_KEYUP:
        case WM_SYSKEYUP:
            s_sawKeys = true;
            return OnKey(NormalizeVk(wp, lp), false, false, false);
        case WM_CHAR:
            if (!open) return false;
            Push({Ev::Char, static_cast<int>(wp)});
            return true;

        case WM_MOUSEMOVE:
            s_sawMouse = true;
            s_lastMouseMsg = GetTickCount64();
            LogOnce(s_logMouse, "mouse");
            if (!open) return false;
            Push({Ev::Pos, 0, static_cast<float>(GET_X_LPARAM(lp)), static_cast<float>(GET_Y_LPARAM(lp))});
            return true;
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        {
            s_sawMouse = true;
            s_lastMouseMsg = GetTickCount64();
            LogOnce(s_logMouse, "mouse");
            if (!open) return false;
            int button = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK) ? 0 : 1;
            bool down = msg != WM_LBUTTONUP && msg != WM_RBUTTONUP;
            Push({Ev::Pos, 0, static_cast<float>(GET_X_LPARAM(lp)), static_cast<float>(GET_Y_LPARAM(lp))});
            if (button == 0) TraceLeft("wm_lbutton", 0, down);
            {
                std::lock_guard lock(s_frameMutex);
                ReportButton(3, button, down);
            }
            return down;
        }
        case WM_POINTERUPDATE:
        case WM_POINTERDOWN:
        case WM_POINTERUP:
        {
            s_sawMouse = true;
            s_lastMouseMsg = GetTickCount64();
            LogOnce(s_logPointer, "pointer");
            if (!open) return false;
            POINTER_INFO info = {};
            if (GetPointerInfo(GET_POINTERID_WPARAM(wp), &info) && !Input::NewPointerFrame(info.frameId))
                return msg != WM_POINTERUP;
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}; // screen coordinates
            ScreenToClient(hwnd, &pt);
            Push({Ev::Pos, 0, static_cast<float>(pt.x), static_cast<float>(pt.y)});
            TraceLeft("wm_pointer", info.frameId, IS_POINTER_FIRSTBUTTON_WPARAM(wp) != 0);
            {
                std::lock_guard lock(s_frameMutex);
                ReportButton(0, 0, IS_POINTER_FIRSTBUTTON_WPARAM(wp) != 0);
                ReportButton(0, 1, IS_POINTER_SECONDBUTTON_WPARAM(wp) != 0);
                ReportButton(0, 2, IS_POINTER_THIRDBUTTON_WPARAM(wp) != 0);
            }
            return msg != WM_POINTERUP;
        }
        case WM_MOUSEWHEEL:
        case WM_POINTERWHEEL:
            if (!open) return false;
        {
            POINTER_INFO info = {};
            if (msg == WM_POINTERWHEEL && !GetPointerInfo(GET_POINTERID_WPARAM(wp), &info)) info.frameId = 0;
            Input::Wheel(GET_WHEEL_DELTA_WPARAM(wp) / static_cast<float>(WHEEL_DELTA), info.frameId);
            return true;
        }
        case WM_INPUT:
        {
            RAWINPUT raw;
            UINT size = sizeof raw;
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1))
                return false;
            if (raw.header.dwType == RIM_TYPEMOUSE)
            {
                // Never swallow: CoreWindow turns raw mouse into MouseDevice.MouseMoved, which feeds the
                // virtual cursor. The game's handler for it is skipped by GameHooks while the menu is open.
                LogOnce(s_logRawMouse, "raw mouse");
                return false;
            }
            if (raw.header.dwType != RIM_TYPEKEYBOARD) return false;
            LogOnce(s_logRawKey, "raw keyboard");

            // Bedrock reads the keyboard through raw input; regular WM_KEYDOWN never arrives.
            const RAWKEYBOARD& kb = raw.data.keyboard;
            int vk = kb.VKey;
            if (vk == 0 || vk >= 255) return false;
            bool e0 = (kb.Flags & RI_KEY_E0) != 0;
            if (vk == VK_SHIFT) vk = kb.MakeCode == 0x36 ? VK_RSHIFT : VK_LSHIFT;
            else if (vk == VK_CONTROL) vk = e0 ? VK_RCONTROL : VK_LCONTROL;
            else if (vk == VK_MENU) vk = e0 ? VK_RMENU : VK_LMENU;
            bool down = !(kb.Flags & RI_KEY_BREAK);
            bool repeat = down && s_down[vk];
            s_down[vk] = down;
            if (s_sawKeys) return open && down; // WM_KEYDOWN path already handles this key
            return OnKey(vk, down, repeat, true);
        }
        }
        return false;
    }

    void PollInput(HWND hwnd, float width, float height)
    {
        ImGuiIO& io = ImGui::GetIO();
        RECT rc;
        GetClientRect(hwnd, &rc);
        float sx = rc.right > 0 ? width / rc.right : 1.f;
        float sy = rc.bottom > 0 ? height / rc.bottom : 1.f;

        std::vector<Event> events;
        {
            std::lock_guard lock(s_mutex);
            events.swap(s_events);
        }

        const ULONGLONG now = GetTickCount64();
        auto toggle = [&] {
            // Event and polling paths can both see one press; ignore the second.
            if (now - s_lastToggle < 250) return;
            s_lastToggle = now;
            State::open = !State::open;
            CoreWindowInput::RequestMenuMode(State::open);
            if (!State::open)
            {
                io.AddMouseButtonEvent(0, false);
                io.AddMouseButtonEvent(1, false);
                io.AddMouseButtonEvent(2, false);
                std::lock_guard lock(s_frameMutex);
                for (ButtonState& b : s_buttons) b = {}; // a button held while closing must not stick
            }
        };
        if (State::closeRequested.exchange(false) && State::open) toggle();

        // Virtual cursor: starts centred whenever the menu opens in-world.
        const bool virtualCursor = State::open && State::virtualCursor;
        if (virtualCursor && !s_virtualActive)
        {
            s_virtualX = width * 0.5f;
            s_virtualY = height * 0.5f;
            AddMousePos(io, s_virtualX, s_virtualY);
        }
        s_virtualActive = virtualCursor;

        for (const Event& e : events)
        {
            switch (e.type)
            {
            case Ev::Pos:
                // In-world (cursor hidden) event positions are frozen at the lock point; the real
                // position is polled below instead.
                if (!virtualCursor && !State::drawCursor) AddMousePos(io, e.x * sx, e.y * sy);
                break;
            case Ev::Delta:
                if (!virtualCursor) break;
                s_virtualX = std::clamp(s_virtualX + e.x, 0.f, width - 1.f);
                s_virtualY = std::clamp(s_virtualY + e.y, 0.f, height - 1.f);
                AddMousePos(io, s_virtualX, s_virtualY);
                break;
            case Ev::Button: io.AddMouseButtonEvent(e.a, e.down); break;
            case Ev::Wheel: io.AddMouseWheelEvent(0, e.x); break;
            case Ev::Char: io.AddInputCharacterUTF16(static_cast<ImWchar16>(e.a)); break;
            case Ev::Toggle: toggle(); break;
            case Ev::Bind:
                Menu::OnBind(e.a); // menu decides what the captured key binds (menu key or a module)
                State::bindingKey = false;
                break;
            case Ev::ModuleKey: Modules::OnKey(e.a); break;
            case Ev::Key:
                if (ImGuiKey k = ToImGuiKey(e.a); k != ImGuiKey_None) io.AddKeyEvent(k, e.down);
                if (e.a == VK_LCONTROL || e.a == VK_RCONTROL) io.AddKeyEvent(ImGuiMod_Ctrl, e.down);
                if (e.a == VK_LSHIFT || e.a == VK_RSHIFT) io.AddKeyEvent(ImGuiMod_Shift, e.down);
                break;
            }
        }

        // Fallback polling: the menu key is always polled too (paused CoreWindow input may stop key
        // events while the menu is open); the toggle debounce prevents double toggles.
        HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        bool focused = fgPid == GetCurrentProcessId() || fg == GetAncestor(hwnd, GA_ROOT) || fg == GetParent(hwnd);
        static bool s_wasFocused = true;
        if (s_wasFocused && !focused) State::ReleaseKeys();
        s_wasFocused = focused;

        if (focused)
        {
            if (State::bindingKey)
            {
                for (int vk = 0x08; vk <= 0xFE; ++vk)
                {
                    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LBUTTON || vk == VK_RBUTTON) continue;
                    if (!(GetAsyncKeyState(vk) & 0x8000)) continue;
                    Menu::OnBind(vk);
                    State::bindingKey = false;
                    s_pollWasDown = true;
                    break;
                }
            }
            else
            {
                bool down = (GetAsyncKeyState(State::menuKey) & 0x8000) != 0;
                if (down && !s_pollWasDown && !State::textInput && State::MenuKeyWorks()) toggle();
                s_pollWasDown = down;
            }
        }

        // Poll the mouse whenever window messages stopped arriving (e.g. while input is paused).
        // In-world (we draw the cursor): CoreWindow.PointerPosition is the only live source; event
        // positions are frozen at the lock point. Read it on the UI thread every frame.
        float cx, cy;
        if (State::open && State::drawCursor && !virtualCursor)
        {
            CoreWindowInput::RequestCursorPoll();
            if (CoreWindowInput::CursorPosition(cx, cy)) AddMousePos(io, cx, cy);
        }
        // Otherwise fall back to GetCursorPos only when mouse messages stopped arriving.
        else if (State::open && !virtualCursor && focused && now - s_lastMouseMsg > 300)
        {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            AddMousePos(io, pt.x * sx, pt.y * sy); // position only: button state can't be polled in the AppContainer
        }

        static ULONGLONG lastCursorCheck = 0;
        if (State::open && now - lastCursorCheck > 250)
        {
            lastCursorCheck = now;
            CoreWindowInput::RequestMenuMode(true); // re-evaluates system vs virtual cursor on the UI thread
        }

        if (!State::open) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
}
