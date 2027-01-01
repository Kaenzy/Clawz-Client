// Window procedure subclass and cursor control for the GDK (Win32) game, see platform.h.
#include "platform.h"
#include "gameinput.h"
#include "menu.h"
#include "state.h"
#include "MinHook.h"
#include <atomic>

namespace
{
    HWND s_hwnd;
    WNDPROC s_origWndProc;
    UINT s_msgMenuMode;

    using ShowCursorFn = int(WINAPI*)(BOOL);
    using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
    using SetCursorFn = HCURSOR(WINAPI*)(HCURSOR);
    ShowCursorFn oShowCursor = ShowCursor; // replaced by the trampolines once hooked
    ClipCursorFn oClipCursor = ClipCursor;
    SetCursorFn oSetCursor = SetCursor;

    // What the game last asked for (replayed when the menu closes).
    bool s_gameShow = true;
    bool s_gameClip = false;
    RECT s_gameClipRect{};
    HCURSOR s_gameCursor = nullptr;
    bool s_gameShowSeen = false; // the game has called ShowCursor since we are loaded: s_gameShow is what it wants, not a guess
    bool s_menuMode = false; // window thread: cursor currently held by the menu

    void UpdateGameCursorState() { State::gameCursorVisible = s_gameShow && !s_gameClip; }

    int WINAPI hkShowCursor(BOOL show)
    {
        s_gameShow = show != FALSE, s_gameShowSeen = true;
        UpdateGameCursorState();
        if (s_menuMode) return show ? 0 : -1; // keep ours visible; the call is replayed on close
        return oShowCursor(show);
    }
    std::atomic<bool> s_noPause = false; // debug (clawz.page "nopause:1"): the game never sees focus loss

    std::atomic<bool> s_centerMouse = false;
    void MouseToCenter()
    {
        RECT rc;
        GetClientRect(s_hwnd, &rc);
        POINT c{rc.right / 2, rc.bottom / 2};
        ClientToScreen(s_hwnd, &c);
#ifdef CLAWZ_HOST
        Log("platform: mouse to the middle"); // never the real one
#else
        SetCursorPos(c.x, c.y);
#endif
    }

    BOOL WINAPI hkClipCursor(const RECT* rc)
    {
        const bool released = s_gameClip && !rc;
        s_gameClip = rc != nullptr;
        if (rc) s_gameClipRect = *rc;
        UpdateGameCursorState();
        if (s_menuMode) return TRUE;
        if (rc && s_noPause && GetForegroundWindow() != s_hwnd) return TRUE; // the user works in another window: their mouse stays free
#ifdef CLAWZ_HOST
        const BOOL ok = TRUE;
        const bool front = true;
#else
        const BOOL ok = oClipCursor(rc);
        const bool front = GetForegroundWindow() == s_hwnd; // not when the player switches to another window
#endif
        if (released && s_centerMouse && front) MouseToCenter();
        return ok;
    }
    HCURSOR WINAPI hkSetCursor(HCURSOR c)
    {
        s_gameCursor = c;
        if (s_menuMode) return oSetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512) /* IDC_ARROW */));
        return oSetCursor(c);
    }

    // ShowCursor keeps a display counter: step it until the cursor is shown (>= 0) or hidden (< 0).
    void SetShown(bool shown)
    {
        for (int i = 0; i < 64; ++i)
        {
            const int count = oShowCursor(shown);
            if (shown ? count >= 0 : count < 0) break;
        }
    }

    // The game has a screen open, but the arrow isn't there (hidden, or without an image): bring it back. Asked when the mouse
    // moves over the window: Windows itself hides the arrow while somebody types, until then.
    void KeepCursorVisible()
    {
#ifndef CLAWZ_HOST
        if (s_menuMode || !s_gameShowSeen || !s_gameShow || s_gameClip || GetForegroundWindow() != s_hwnd) return;
        CURSORINFO ci{sizeof ci};
        if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SUPPRESSED) || ((ci.flags & CURSOR_SHOWING) && ci.hCursor)) return;
        SetShown(true);
        oSetCursor(s_gameCursor ? s_gameCursor : LoadCursorW(nullptr, MAKEINTRESOURCEW(32512) /* IDC_ARROW */));
        static int told = 0;
        if (told++ < 20) Log("platform: the cursor was missing in a screen (flags %lu, image %p), shown again", ci.flags, ci.hCursor);
#endif
    }

    void ApplyMenuMode(bool open)
    {
#ifdef CLAWZ_HOST
        return; // never touches the real cursor
#endif
        if (open == s_menuMode) return;
        s_menuMode = open;
        if (open)
        {
            oClipCursor(nullptr);
            SetShown(true);
            oSetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512) /* IDC_ARROW */));
            // Start in the middle of the window, like the game's own menus.
            if (!s_gameShow || s_gameClip)
                MouseToCenter();
        }
        else
        {
            SetShown(s_gameShow);
            // The game's rectangle can be from before a resolution change: then use the window as it is now.
            RECT now{}, common;
            GetClientRect(s_hwnd, &now);
            MapWindowPoints(s_hwnd, nullptr, reinterpret_cast<POINT*>(&now), 2);
            if (s_gameClip && (!IntersectRect(&common, &now, &s_gameClipRect) || !EqualRect(&common, &s_gameClipRect))) s_gameClipRect = now;
            oClipCursor(s_gameClip ? &s_gameClipRect : nullptr);
            oSetCursor(s_gameCursor);
        }
        Log("platform: menu mode %s (game cursor %s, clip %s)", open ? "on" : "off", s_gameShow ? "shown" : "hidden",
            s_gameClip ? "on" : "off");
    }

    LRESULT CALLBACK HookedWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_ACTIVATE) GameInputHooks::OnFocus(LOWORD(wp) != WA_INACTIVE); // at once, PollInput looks once a frame
        if (s_noPause && ((msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) || (msg == WM_ACTIVATEAPP && !wp) || msg == WM_KILLFOCUS ||
                          (msg == WM_NCACTIVATE && !wp)))
            return msg == WM_NCACTIVATE ? TRUE : 0;
        if (msg == s_msgMenuMode)
        {
            ApplyMenuMode(wp != 0);
            return 0;
        }
        if (msg == WM_SETCURSOR && s_menuMode && LOWORD(lp) == HTCLIENT)
        {
            oSetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512) /* IDC_ARROW */));
            return TRUE;
        }
        // Alt-tab / focus loss while open: the game re-grabs on activation; keep the cursor ours.
        if (msg == WM_ACTIVATE && s_menuMode && LOWORD(wp) != WA_INACTIVE) PostMessageW(hwnd, s_msgMenuMode, 1, 0);
        if (Menu::HandleMessage(hwnd, msg, wp, lp))
            return msg == WM_INPUT ? DefWindowProcW(hwnd, msg, wp, lp) : 0; // WM_INPUT needs DefWindowProc cleanup
        const LRESULT result = CallWindowProcW(s_origWndProc, hwnd, msg, wp, lp);
        if (msg == WM_MOUSEMOVE) KeepCursorVisible(); // after the game has set its own
        return result;
    }

    template <class T>
    bool HookExport(const char* name, void* detour, T& original)
    {
        void* target = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), name));
        if (!target || MH_CreateHook(target, detour, reinterpret_cast<void**>(&original)) != MH_OK ||
            MH_EnableHook(target) != MH_OK)
        {
            Log("platform: hooking %s failed", name);
            return false;
        }
        return true;
    }
}

namespace Platform
{
    HWND FindGameWindow()
    {
        struct Search { DWORD pid; HWND best; LONG area; } s{GetCurrentProcessId(), nullptr, -1};
        EnumWindows(
            [](HWND h, LPARAM p) -> BOOL {
                auto* s = reinterpret_cast<Search*>(p);
                DWORD pid = 0;
                GetWindowThreadProcessId(h, &pid);
                if (pid != s->pid || !IsWindowVisible(h)) return TRUE;
                RECT rc;
                GetClientRect(h, &rc);
                const LONG area = rc.right * rc.bottom;
                if (area > s->area) s->best = h, s->area = area;
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&s));
        return s.best;
    }

    bool Install(HWND hwnd)
    {
        s_hwnd = hwnd;
        s_msgMenuMode = RegisterWindowMessageW(L"Clawz.MenuMode");
        // The game's current cursor state isn't readable afterwards: assume in-world when the cursor
        // is hidden right now (CURSORINFO) and clipped.
        CURSORINFO ci{sizeof ci};
        RECT clip{}, wr{};
        GetCursorInfo(&ci);
        GetClipCursor(&clip);
        GetWindowRect(hwnd, &wr);
        s_gameShow = (ci.flags & CURSOR_SHOWING) != 0;
        s_gameClip = clip.right - clip.left < wr.right - wr.left; // clipped to (part of) the window, not the desktop
        if (s_gameClip) s_gameClipRect = clip;
#ifdef CLAWZ_HOST
        s_gameShow = true, s_gameClip = false; // not the real cursor: somebody may be playing meanwhile
#endif
        s_gameCursor = ci.hCursor ? ci.hCursor : LoadCursorW(nullptr, MAKEINTRESOURCEW(32512) /* IDC_ARROW */); // none while hidden: given back like that, the next screen would have no arrow
        UpdateGameCursorState();

        bool ok = HookExport("ShowCursor", &hkShowCursor, oShowCursor) & HookExport("ClipCursor", &hkClipCursor, oClipCursor) &
                  HookExport("SetCursor", &hkSetCursor, oSetCursor);
        s_origWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HookedWndProc)));
        char cls[128] = "";
        GetClassNameA(hwnd, cls, sizeof cls);
        Log("platform: window %p class '%s', wndproc %s, cursor hooks %s, cursor %s%s", hwnd, cls, s_origWndProc ? "hooked" : "FAILED",
            ok ? "ok" : "partial", s_gameShow ? "shown" : "hidden", s_gameClip ? " clipped" : "");
        return s_origWndProc != nullptr;
    }

    void Follow(HWND hwnd)
    {
        if (!s_origWndProc || hwnd == s_hwnd) return;
        Log("platform: the game has a new window %p", hwnd);
        if (IsWindow(s_hwnd)) SetWindowLongPtrW(s_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(s_origWndProc));
        s_hwnd = hwnd;
        s_origWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HookedWndProc)));
    }

    void Uninstall()
    {
        if (!s_origWndProc) return;
        DWORD_PTR ignored;
        SendMessageTimeoutW(s_hwnd, s_msgMenuMode, 0, 0, SMTO_BLOCK, 2000, &ignored); // give the cursor back
        SetWindowLongPtrW(s_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(s_origWndProc));
        s_origWndProc = nullptr;
    }

    void RequestMenuMode(bool open)
    {
        GameInputHooks::OnMenu(open);
        if (s_hwnd) PostMessageW(s_hwnd, s_msgMenuMode, open ? 1 : 0, 0);
    }

    HWND Window() { return s_hwnd; }
    void SetCenterMouse(bool on) { s_centerMouse = on; }
#ifdef CLAWZ_HOST
    void TestGrab(bool grabbed)
    {
        const RECT spot{10, 10, 10, 10};
        hkClipCursor(grabbed ? &spot : nullptr);
    }
#endif
    void SetNoPause(bool on) { s_noPause = on; }
}

