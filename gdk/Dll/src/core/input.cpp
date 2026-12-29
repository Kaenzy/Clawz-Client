// Input for the GDK (Win32) game: window messages arrive on the game window's thread (platform.cpp
// subclass) and are queued for the render thread, where ImGui consumes them. While the menu is open,
// keyboard, mouse and raw input messages are swallowed so the game doesn't see them; the cursor is
// freed by platform.cpp, so its position is simply polled with GetCursorPos.
#include "paths.h"
#include "menu.h"
#include "state.h"
#include "platform.h"
#include "gameinput.h"
#include "clicks.h"
#include "game.h"
#include "uitree.h"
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
        const bool mouse = vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2; // types nothing
        if (!repeat && vk == State::menuKey && (mouse || !State::textInput) && State::MenuKeyWorks())
        {
            Push({Ev::Toggle});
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

    // The mouse as keys. In the world the game's readings report it (gameinput.cpp), everywhere else window messages:
    // one source at a time, or a click counts twice.
    bool OtherSource(bool fromGame) { return !fromGame && !State::open && !State::gameCursorVisible && GameInputHooks::Reading(); }
}

namespace Input
{
    bool Key(int vk, bool down, bool repeat)
    {
        s_sawKeys = true;
        if (vk > 0 && vk < 256) s_down[vk] = down;
        return OnKey(vk, down, repeat, false); // characters come from CharacterReceived
    }

    bool MouseKey(int vk, bool down, bool fromGame)
    {
        if (down && OtherSource(fromGame)) return false;
        return OnKey(vk, down, false, false);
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

    bool Pointer(float x, float y, bool left, bool right, bool middle, uint32_t frame)
    {
        s_sawMouse = true;
        s_lastMouseMsg = GetTickCount64();
        if (!State::open || !Input::NewPointerFrame(frame)) return false;
        Push({Ev::Pos, 0, x, y});
        Push({Ev::Button, 0, 0, 0, left});
        Push({Ev::Button, 1, 0, 0, right});
        Push({Ev::Button, 2, 0, 0, middle});
        return true;
    }

    void Wheel(float delta)
    {
        if (State::open) Push({Ev::Wheel, 0, delta});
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
            Push({Ev::Button, button, 0, 0, down});
            return down;
        }
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
        {
            const bool middle = msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MBUTTONDBLCLK;
            const bool down = msg != WM_MBUTTONUP && msg != WM_XBUTTONUP;
            const int vk = middle ? VK_MBUTTON : GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2;
            const bool forMenu = middle && open && !(down && (State::bindingKey || State::menuKey == VK_MBUTTON));
            const bool taken = Input::MouseKey(vk, down, false);
            if (!forMenu) return taken;
            Push({Ev::Pos, 0, static_cast<float>(GET_X_LPARAM(lp)), static_cast<float>(GET_Y_LPARAM(lp))});
            Push({Ev::Button, 2, 0, 0, down}); // pins a module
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
            Push({Ev::Button, 0, 0, 0, IS_POINTER_FIRSTBUTTON_WPARAM(wp) != 0});
            Push({Ev::Button, 1, 0, 0, IS_POINTER_SECONDBUTTON_WPARAM(wp) != 0});
            Push({Ev::Button, 2, 0, 0, IS_POINTER_THIRDBUTTON_WPARAM(wp) != 0});
            return msg != WM_POINTERUP;
        }
        case WM_MOUSEWHEEL:
        case WM_POINTERWHEEL:
            if (!open) return State::zoomScroll; // counted in gameinput.cpp

            if (POINTER_INFO info = {}; msg == WM_POINTERWHEEL && GetPointerInfo(GET_POINTERID_WPARAM(wp), &info) &&
                                        !Input::NewPointerFrame(info.frameId))
                return true;
            Push({Ev::Wheel, 0, GET_WHEEL_DELTA_WPARAM(wp) / static_cast<float>(WHEEL_DELTA)});
            return true;
        case WM_INPUT:
        {
            RAWINPUT raw;
            UINT size = sizeof raw;
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1))
                return false;
            if (raw.header.dwType == RIM_TYPEMOUSE)
            {
                // Kept from the game while the menu is open. Clicks are counted in gameinput.cpp: no raw mouse message
                // was ever seen from 1.26 (clawz.log).
                LogOnce(s_logRawMouse, "raw mouse");
                const USHORT f = raw.data.mouse.usButtonFlags;
                if ((f & RI_MOUSE_WHEEL) && !open && State::zoomScroll)
                    return true; // scroll-to-zoom (counted in gameinput.cpp): the hotbar doesn't scroll
                return open;
            }
            if (raw.header.dwType != RIM_TYPEKEYBOARD) return false;
            if (GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUTSINK) return false; // typed in another window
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
            Log("menu: %s", State::open ? "open" : "closed");
            Platform::RequestMenuMode(State::open);
            if (!State::open)
            {
                io.AddMouseButtonEvent(0, false);
                io.AddMouseButtonEvent(1, false);
                io.AddMouseButtonEvent(2, false);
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

#ifndef CLAWZ_HOST // there: clawz.page "typing:1"
        State::gameTyping = Game::LocalPlayer() && !UiTree::PauseScreenOpen(); // any screen in a world but the pause one
#endif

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

        // Keys come as window messages (Win32 window): no polling. Focus only gates the cursor poll.
        HWND fg = GetForegroundWindow();
        const bool focused = fg == hwnd || fg == GetAncestor(hwnd, GA_ROOT);

        // A button released while the window was away or changing its resolution is never reported: without this it
        // stays down for ImGui and nothing can be dragged or clicked any more.
        static ImVec2 lastSize{};
        static bool wasFocused = true;
        if (wasFocused && !focused) State::ReleaseKeys();
        GameInputHooks::OnFocus(focused);
        if ((wasFocused && !focused) || lastSize.x != width || lastSize.y != height)
        {
            if (lastSize.x > 0.f && (lastSize.x != width || lastSize.y != height))
                Log("input: picture %.0fx%.0f, window %ldx%ld", width, height, rc.right, rc.bottom);
            for (int b = 0; b < 3; ++b) io.AddMouseButtonEvent(b, false);
        }
        lastSize = {width, height}, wasFocused = focused;

        // The cursor is free while the menu is open (platform.cpp): its real position, every frame.
        if (State::open && focused)
        {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            AddMousePos(io, pt.x * sx, pt.y * sy);
        }

        if (!State::open) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
}
