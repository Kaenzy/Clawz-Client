// Keyboard for a UWP game. CoreWindow delivers keys through the WinRT input pipeline, not through
// window messages or raw input, so we subscribe to the dispatcher's AcceleratorKeyActivated event
// (raised before the game's own KeyDown handlers) and to CharacterReceived for text.
// Both registration and removal must run on the game's UI thread.
#include "corewindow.h"
#include "gamehooks.h"
#include "menu.h"
#include "state.h"
#include "MinHook.h"
#include <windows.ui.core.h>
#include <windows.ui.input.h>
#include <wrl.h>
#include <wrl/wrappers/corewrappers.h>
#include <atomic>
#include <windows.system.h>
#include <windows.ui.viewmanagement.h>

using namespace Microsoft::WRL;
using namespace Microsoft::WRL::Wrappers;
using namespace ABI::Windows::UI::Core;
namespace WF = ABI::Windows::Foundation;

namespace
{
    ComPtr<ICoreWindow> s_window;
    ComPtr<ICoreAcceleratorKeys> s_accel;
    EventRegistrationToken s_keyToken = {}, s_charToken = {};
    EventRegistrationToken s_pressToken = {}, s_releaseToken = {}, s_moveToken = {}, s_wheelToken = {};
    bool s_registered = false;
    bool s_loggedKey = false;
    bool s_loggedPointer = false;

    HWND s_hwnd = nullptr;
    UINT s_menuModeMsg = RegisterWindowMessageW(L"Clawz.MenuMode");
    UINT s_fullscreenMsg = RegisterWindowMessageW(L"Clawz.Fullscreen");
    std::atomic<bool> s_menuMode = false; // read by hooks that may run on other threads
    UINT s_cursorPollMsg = RegisterWindowMessageW(L"Clawz.CursorPoll");
    std::atomic<bool> s_pollPending = false, s_cursorValid = false;
    std::atomic<float> s_cursorX = 0.f, s_cursorY = 0.f;

    // ---- CoreWindow method hooks (Windows.UI.dll) -------------------------------------------
    // In-world the game hides the cursor (PointerCursor = null), pins it to the window centre
    // (ICoreWindow2::PointerPosition) and polls mouse buttons with GetAsyncKeyState/GetKeyState.
    // While the menu is open: the game's cursor requests are remembered instead of applied (we show
    // an arrow), recentering is ignored, and polled keys read as "not pressed".
    using PutCursorFn = HRESULT(STDMETHODCALLTYPE*)(ICoreWindow*, ICoreCursor*);
    using KeyStateFn = HRESULT(STDMETHODCALLTYPE*)(ICoreWindow*, ABI::Windows::System::VirtualKey, CoreVirtualKeyStates*);
    using PutPositionFn = HRESULT(STDMETHODCALLTYPE*)(ICoreWindow2*, WF::Point);
    PutCursorFn oPutPointerCursor;
    KeyStateFn oGetAsyncKeyState, oGetKeyState;
    PutPositionFn oPutPointerPosition;
    bool s_cursorHooks = false;
    ComPtr<ICoreCursor> s_arrow;
    ComPtr<ICoreCursor> s_gameCursor; // what the game asked for while the menu was open
    std::atomic<bool> s_loggedPoll = false;

    HRESULT STDMETHODCALLTYPE hkPutPointerCursor(ICoreWindow* self, ICoreCursor* cursor)
    {
        State::gameCursorVisible = cursor != nullptr; // null = in-world (crosshair HUD)
        if (s_menuMode)
        {
            s_gameCursor = cursor; // applied when the menu closes
            return S_OK;
        }
        return oPutPointerCursor(self, cursor);
    }

    HRESULT KeyStateCommon(KeyStateFn original, ICoreWindow* self, ABI::Windows::System::VirtualKey key, CoreVirtualKeyStates* state)
    {
        if (State::open && state)
        {
            if (!s_loggedPoll.exchange(true)) Log("corewindow: game polled key %d while menu open (reported up)", static_cast<int>(key));
            *state = CoreVirtualKeyStates_None;
            return S_OK;
        }
        return original(self, key, state);
    }
    HRESULT STDMETHODCALLTYPE hkGetAsyncKeyState(ICoreWindow* self, ABI::Windows::System::VirtualKey key, CoreVirtualKeyStates* state)
    {
        return KeyStateCommon(oGetAsyncKeyState, self, key, state);
    }
    HRESULT STDMETHODCALLTYPE hkGetKeyState(ICoreWindow* self, ABI::Windows::System::VirtualKey key, CoreVirtualKeyStates* state)
    {
        return KeyStateCommon(oGetKeyState, self, key, state);
    }

    HRESULT STDMETHODCALLTYPE hkPutPointerPosition(ICoreWindow2* self, WF::Point pos)
    {
        if (State::open) return S_OK; // don't pin the cursor while the menu is open
        return oPutPointerPosition(self, pos);
    }

    void InstallCursorHooks()
    {
        void** vt = *reinterpret_cast<void***>(s_window.Get());
        ComPtr<ICoreWindow2> window2;
        if (FAILED(s_window.As(&window2))) { Log("corewindow: no ICoreWindow2"); return; }
        void** vt2 = *reinterpret_cast<void***>(window2.Get());

        struct { void* target; void* detour; void** original; const char* name; } hooks[] = {
            {vt[15], &hkPutPointerCursor, reinterpret_cast<void**>(&oPutPointerCursor), "put_PointerCursor"},
            {vt[20], &hkGetAsyncKeyState, reinterpret_cast<void**>(&oGetAsyncKeyState), "GetAsyncKeyState"},
            {vt[21], &hkGetKeyState, reinterpret_cast<void**>(&oGetKeyState), "GetKeyState"},
            {vt2[6], &hkPutPointerPosition, reinterpret_cast<void**>(&oPutPointerPosition), "put_PointerPosition"},
        };
        bool ok = true;
        for (auto& h : hooks)
        {
            MH_STATUS st = MH_CreateHook(h.target, h.detour, h.original);
            if (st == MH_OK) st = MH_EnableHook(h.target);
            if (st != MH_OK) { Log("corewindow: hook %s failed (%d)", h.name, st); ok = false; }
        }
        s_cursorHooks = ok;
        ComPtr<ICoreCursor> current;
        s_window->get_PointerCursor(&current);
        State::gameCursorVisible = current != nullptr;

        ComPtr<ICoreCursorFactory> factory;
        if (SUCCEEDED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_UI_Core_CoreCursor).Get(), IID_PPV_ARGS(&factory))))
            factory->CreateCursor(CoreCursorType_Arrow, 0, &s_arrow);
        if (!s_arrow) Log("corewindow: could not create arrow cursor");
        Log("corewindow: cursor/key-state hooks %s", ok ? "installed" : "INCOMPLETE (virtual cursor fallback)");
    }
    std::atomic<float> s_dipScale = 1.f;

    void UpdateDipScale()
    {
        WF::Rect bounds = {};
        RECT rc = {};
        if (s_window && SUCCEEDED(s_window->get_Bounds(&bounds)) && bounds.Width > 0 && GetClientRect(s_hwnd, &rc) && rc.right > 0)
            s_dipScale = rc.right / bounds.Width;
    }

    void MarkHandled(IInspectable* args)
    {
        ComPtr<ICoreWindowEventArgs> e;
        if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&e)))) e->put_Handled(true);
    }

    // Mouse buttons only arrive through CoreWindow pointer events (the window procedure sees moves only).
    // Positions are in DIPs relative to the window; convert to client pixels.
    HRESULT OnPointer(ICoreWindow* sender, IPointerEventArgs* args, bool wheelEvent)
    {
        ComPtr<ABI::Windows::UI::Input::IPointerPoint> point;
        if (FAILED(args->get_CurrentPoint(&point)) || !point) return S_OK;
        WF::Point pos = {};
        point->get_Position(&pos);
        ComPtr<ABI::Windows::UI::Input::IPointerPointProperties> props;
        boolean left = false, right = false, middle = false;
        INT32 wheel = 0;
        if (SUCCEEDED(point->get_Properties(&props)) && props)
        {
            props->get_IsLeftButtonPressed(&left);
            props->get_IsRightButtonPressed(&right);
            props->get_IsMiddleButtonPressed(&middle);
            props->get_MouseWheelDelta(&wheel);
        }
        WF::Rect bounds = {};
        sender->get_Bounds(&bounds);
        RECT rc = {};
        GetClientRect(s_hwnd, &rc);
        float sx = bounds.Width > 0 ? rc.right / bounds.Width : 1.f;
        float sy = bounds.Height > 0 ? rc.bottom / bounds.Height : 1.f;

        if (!s_loggedPointer)
        {
            s_loggedPointer = true;
            Log("corewindow: first pointer event (%.0f,%.0f dips, scale %.2f)", pos.X, pos.Y, sx);
        }
        UINT32 frame = 0;
        point->get_FrameId(&frame);
        Input::Pointer(pos.X * sx, pos.Y * sy, left != 0, right != 0, middle != 0, frame, 1);
        if (wheelEvent && wheel) Input::Wheel(wheel / static_cast<float>(WHEEL_DELTA), frame);
        return S_OK;
    }
}

namespace CoreWindowInput
{
    UINT MenuModeMessage() { return s_menuModeMsg; }

    UINT FullscreenMessage() { return s_fullscreenMsg; }
    bool RequestFullscreenToggle() { return s_hwnd && PostMessageW(s_hwnd, s_fullscreenMsg, 0, 0); }
    void ToggleFullscreen()
    {
        // Same as the system's own fullscreen switch for UWP apps: ApplicationView of this (UI) thread.
        namespace VM = ABI::Windows::UI::ViewManagement;
        ComPtr<VM::IApplicationViewStatics2> statics;
        ComPtr<VM::IApplicationView> view;
        ComPtr<VM::IApplicationView3> view3;
        HRESULT hr = RoGetActivationFactory(HStringReference(RuntimeClass_Windows_UI_ViewManagement_ApplicationView).Get(), IID_PPV_ARGS(&statics));
        if (SUCCEEDED(hr)) hr = statics->GetForCurrentView(&view);
        if (SUCCEEDED(hr)) hr = view.As(&view3);
        boolean full = false, ok = false;
        if (SUCCEEDED(hr)) hr = view3->get_IsFullScreenMode(&full);
        if (SUCCEEDED(hr)) hr = full ? view3->ExitFullScreenMode() : view3->TryEnterFullScreenMode(&ok);
        Log("fullscreen: %s -> %08lx%s", full ? "exit" : "enter", static_cast<unsigned long>(hr), !full && SUCCEEDED(hr) && !ok ? " (refused)" : "");
    }

    UINT CursorPollMessage() { return s_cursorPollMsg; }

    void RequestCursorPoll()
    {
        // At most one request in flight, so a busy UI thread is never flooded.
        if (s_hwnd && !s_pollPending.exchange(true)) PostMessageW(s_hwnd, s_cursorPollMsg, 0, 0);
    }

    void PollCursor()
    {
        s_pollPending = false;
        if (!s_window) return;
        WF::Point pos = {};
        WF::Rect bounds = {};
        if (FAILED(s_window->get_PointerPosition(&pos)) || FAILED(s_window->get_Bounds(&bounds))) return;
        UpdateDipScale(); // the resolution or display scale can change while the menu is open
        const float scale = s_dipScale; // both are DIPs in screen space
        s_cursorX = (pos.X - bounds.X) * scale;
        s_cursorY = (pos.Y - bounds.Y) * scale;
        s_cursorValid = true;
        CURSORINFO info = {sizeof info};
        const bool shown = GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING) && info.hCursor;
        if (shown != State::systemCursorShown.exchange(shown)) Log("system cursor %s", shown ? "shown" : "hidden");

        static ULONGLONG lastLog = 0;
        ULONGLONG now = GetTickCount64();
        if (now - lastLog > 1000)
        {
            lastLog = now;
            POINT gc = {};
            GetCursorPos(&gc);
            ComPtr<ICoreCursor> cur;
            s_window->get_PointerCursor(&cur);
            Log("cursor poll: pointer=(%.0f,%.0f) client=(%.0f,%.0f) GetCursorPos=(%ld,%ld) cursor=%s", pos.X, pos.Y,
                s_cursorX.load(), s_cursorY.load(), gc.x, gc.y, cur ? "set" : "null");
        }
    }

    bool CursorPosition(float& x, float& y)
    {
        if (!s_cursorValid) return false;
        x = s_cursorX;
        y = s_cursorY;
        return true;
    }
    float DipScale() { return s_dipScale; }

    void RequestMenuMode(bool open)
    {
        if (s_hwnd) PostMessageW(s_hwnd, s_menuModeMsg, open, 0);
    }

    // While the menu is open the game must not see the pointer: CoreWindow raises pointer events
    // to the game outside of window messages, so pause the window's input and show an arrow cursor.
    void ApplyMenuMode(bool open)
    {
        GameHooks::OnMenuMode(open);
        if (!s_window) return;
        if (s_cursorHooks)
        {
            // The game's cursor requests are deferred until close. In-world the game sets
            // PointerCursor = null, which puts the window in relative mouse mode: Windows freezes the
            // cursor position and only reports deltas. So while the menu is open we set a real cursor
            // (ends relative mode; recentering is ignored by hkPutPointerPosition) and, because that
            // cursor does not render over the in-world game, the menu draws its own at the live position.
            if (open && !s_menuMode)
            {
                UpdateDipScale();
                s_gameCursor.Reset();
                s_window->get_PointerCursor(&s_gameCursor);
                s_menuMode = true; // from here on the game's cursor requests are deferred
                const bool inWorld = !s_gameCursor;
                if (inWorld && s_arrow)
                {
                    HRESULT hr = oPutPointerCursor(s_window.Get(), s_arrow.Get());
                    if (FAILED(hr)) Log("corewindow: setting arrow cursor failed 0x%08X", hr);
                }
                State::drawCursor = inWorld;
                s_loggedPoll = false;
                Log("menu mode on: %s", inWorld ? "in-world (relative mode released, menu draws cursor)" : "game cursor visible (system cursor)");
            }
            else if (!open && s_menuMode)
            {
                s_menuMode = false;
                State::drawCursor = false;
                oPutPointerCursor(s_window.Get(), s_gameCursor.Get()); // apply the game's latest request
                s_gameCursor.Reset();
                Log("menu mode off");
            }
            State::virtualCursor = false;
            return;
        }

        // Fallback without hooks. Called on open and then periodically: the game hides the cursor
        // in-world and shows it again in menus or after losing focus, so re-check.
        // Hidden -> virtual cursor driven by mouse deltas; visible -> system cursor.
        if (open)
        {
            ComPtr<ICoreCursor> current;
            s_window->get_PointerCursor(&current);
            bool wantVirtual = !current;
            if (!s_menuMode || wantVirtual != State::virtualCursor)
                Log("menu mode %s: game cursor %s", s_menuMode ? "update" : "on", current ? "visible (system cursor)" : "hidden (virtual cursor)");
            if (!s_menuMode) UpdateDipScale();
            State::virtualCursor = wantVirtual;
            s_menuMode = true;
        }
        else if (s_menuMode)
        {
            State::virtualCursor = false;
            s_menuMode = false;
            Log("menu mode off");
        }
    }

    bool Register(HWND hwnd)
    {
        s_hwnd = hwnd;
        if (s_registered) return true;

        ComPtr<ICoreWindowStatic> statics;
        HRESULT hr = RoGetActivationFactory(HStringReference(RuntimeClass_Windows_UI_Core_CoreWindow).Get(), IID_PPV_ARGS(&statics));
        if (FAILED(hr)) { Log("corewindow: activation factory failed 0x%08X", hr); return false; }
        hr = statics->GetForCurrentThread(&s_window);
        if (FAILED(hr) || !s_window) { Log("corewindow: GetForCurrentThread failed 0x%08X (not the UI thread?)", hr); return false; }

        ComPtr<ICoreDispatcher> dispatcher;
        s_window->get_Dispatcher(&dispatcher);
        if (!dispatcher || FAILED(dispatcher.As(&s_accel))) { Log("corewindow: no accelerator keys interface"); return false; }

        auto onKey = Callback<WF::ITypedEventHandler<CoreDispatcher*, AcceleratorKeyEventArgs*>>(
            [](ICoreDispatcher*, IAcceleratorKeyEventArgs* args) -> HRESULT {
                CoreAcceleratorKeyEventType type;
                ABI::Windows::System::VirtualKey key;
                CorePhysicalKeyStatus status;
                args->get_EventType(&type);
                args->get_VirtualKey(&key);
                args->get_KeyStatus(&status);

                bool down = type == CoreAcceleratorKeyEventType_KeyDown || type == CoreAcceleratorKeyEventType_SystemKeyDown;
                bool up = type == CoreAcceleratorKeyEventType_KeyUp || type == CoreAcceleratorKeyEventType_SystemKeyUp;
                if (!down && !up) return S_OK;

                int vk = static_cast<int>(key);
                if (vk == VK_SHIFT) vk = status.ScanCode == 0x36 ? VK_RSHIFT : VK_LSHIFT;
                else if (vk == VK_CONTROL) vk = status.IsExtendedKey ? VK_RCONTROL : VK_LCONTROL;
                else if (vk == VK_MENU) vk = status.IsExtendedKey ? VK_RMENU : VK_LMENU;

                if (!s_loggedKey)
                {
                    s_loggedKey = true;
                    Log("corewindow: first key event (vk=0x%02X scan=0x%02X)", vk, status.ScanCode);
                }
                // Only menu-control keys are marked handled: a handled key never becomes a
                // CharacterReceived event, which would break typing. The game's own key handlers
                // are skipped by GameHooks while the menu is open.
                bool control = vk == State::menuKey || vk == VK_ESCAPE || State::bindingKey;
                if (Input::Key(vk, down, down && status.WasKeyDown) && control) MarkHandled(args);
                return S_OK;
            });
        hr = s_accel->add_AcceleratorKeyActivated(onKey.Get(), &s_keyToken);
        if (FAILED(hr)) { Log("corewindow: add_AcceleratorKeyActivated failed 0x%08X", hr); return false; }

        auto onChar = Callback<WF::ITypedEventHandler<CoreWindow*, CharacterReceivedEventArgs*>>(
            [](ICoreWindow*, ICharacterReceivedEventArgs* args) -> HRESULT {
                UINT32 code = 0;
                args->get_KeyCode(&code);
                if (Input::Char(static_cast<int>(code))) MarkHandled(args);
                return S_OK;
            });
        s_window->add_CharacterReceived(onChar.Get(), &s_charToken);

        using PointerHandler = WF::ITypedEventHandler<CoreWindow*, PointerEventArgs*>;
        auto onPointer = Callback<PointerHandler>([](ICoreWindow* w, IPointerEventArgs* a) { return OnPointer(w, a, false); });
        auto onWheel = Callback<PointerHandler>([](ICoreWindow* w, IPointerEventArgs* a) { return OnPointer(w, a, true); });
        s_window->add_PointerPressed(onPointer.Get(), &s_pressToken);
        s_window->add_PointerReleased(onPointer.Get(), &s_releaseToken);
        s_window->add_PointerMoved(onPointer.Get(), &s_moveToken);
        s_window->add_PointerWheelChanged(onWheel.Get(), &s_wheelToken);

        InstallCursorHooks();
        s_registered = true;
        UpdateDipScale();
        Log("corewindow: keyboard events registered (dip scale %.2f)", s_dipScale.load());
        return true;
    }

    void Unregister()
    {
        if (!s_registered) return;
        ApplyMenuMode(false);
        s_hwnd = nullptr;
        s_accel->remove_AcceleratorKeyActivated(s_keyToken);
        s_window->remove_CharacterReceived(s_charToken);
        s_window->remove_PointerPressed(s_pressToken);
        s_window->remove_PointerReleased(s_releaseToken);
        s_window->remove_PointerMoved(s_moveToken);
        s_window->remove_PointerWheelChanged(s_wheelToken);
        s_accel.Reset();
        s_window.Reset();
        s_gameCursor.Reset(); // release WinRT objects on the UI thread, not during DLL teardown
        s_arrow.Reset();
        s_registered = false;
        Log("corewindow: keyboard events removed");
    }
}
