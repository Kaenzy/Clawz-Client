// Mouse and keyboard as the game reads them: Minecraft 1.26 polls GameInput (v2 API, GameInputRedist.dll)
// for mouse look, clicks and wheel, which window messages can't block. The reading object's
// GetMouseState / GetKeyCount / GetKeyState are hooked (shared by every reading of the process).
// Mouse positions are counters that add up all movement, and the game walks the reading history
// (readings queued while the menu was open still come in after it closes), so blocking goes by
// timestamp, per device: each menu opening is an interval; a reading inside one returns the value
// the game saw when it opened (no buttons), later readings have the interval's movement subtracted.
#include "gameinput.h"
#include "clicks.h"
#include "menu.h"
#include "state.h"
#include "MinHook.h"
#include <windows.h>
#include <unknwn.h>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <utility>

namespace
{
    // GameInput v2 (deps\gameinput\v2\GameInput.h): IGameInput IID, GameInputKindMouse, vtable slots.
    constexpr GUID kIidGameInputV2 = {0xBBAA66D2, 0x837A, 0x40F7, {0xA3, 0x03, 0x91, 0x7D, 0x50, 0x09, 0x55, 0xF4}};
    constexpr uint32_t kKindKeyboard = 0x10, kKindMouse = 0x20;
    constexpr int kGetCurrentTimestamp = 3, kGetCurrentReading = 4; // IGameInput
    constexpr int kGetTimestamp = 4, kGetDevice = 5;                 // IGameInputReading
    constexpr int kGetKeyCount = 12, kGetKeyState = 13, kGetMouseState = 14;

    struct MouseState
    {
        uint32_t buttons, positions;
        int64_t x, y, absX, absY, wheelX, wheelY;
    };

    using GetMouseStateFn = bool(STDMETHODCALLTYPE*)(void*, MouseState*);
    using GetKeyCountFn = uint32_t(STDMETHODCALLTYPE*)(void*);
    using GetKeyStateFn = uint32_t(STDMETHODCALLTYPE*)(void*, uint32_t, void*);
    GetMouseStateFn oGetMouseState;
    GetKeyCountFn oGetKeyCount;
    GetKeyStateFn oGetKeyState;

    // Counters handled: relative x / y and the wheels (absolute positions are only held during the menu).
    constexpr int kCounters = 4;
    void Counters(MouseState& m, int64_t* (&f)[kCounters]) { f[0] = &m.x, f[1] = &m.y, f[2] = &m.wheelX, f[3] = &m.wheelY; }

    struct Interval
    {
        uint64_t t0, t1;         // menu opened .. closed (GameInput timestamps)
        bool closed;
        int64_t open[kCounters]; // real counters when it opened
        int64_t off[kCounters];  // movement inside it (set when closed)
        int64_t absX, absY;
    };
    struct Device
    {
        void* device;
        int64_t base[kCounters]; // movement of intervals dropped from the list
        Interval iv[4];
        int count;
        MouseState last; // last real state read
        uint64_t lastTs; // newest reading handed to the game, and its wheel value
        int64_t lastWheel;
        uint32_t buttons; // as the game last saw them
        uint32_t ignored; // pressed in another window or a screen (chat, inventory): don't count until released
    };
    template <class T, size_t N> constexpr int Count(T (&)[N]) { return static_cast<int>(N); }

    std::mutex s_mutex;
    void* s_gameInput = nullptr; // kept while hooked: OnMenu reads timestamps and current states through it
    Device s_devices[8];
    int s_deviceCount = 0;
    bool s_menu = false;
    uint64_t s_menuStart = 0;
    bool s_hooked = false;
    bool s_focused = true;     // the game's window is in front ..
    uint64_t s_focusSince = 0; // .. since then: the game may read older readings only now
    uint32_t s_keys = 0;       // middle and side buttons down, as reported to the keybinds
    int s_elsewhere = 0;       // presses in other windows, not counted (debug)

    void** Vt(void* object) { return *static_cast<void***>(object); }

    uint64_t Now() { return reinterpret_cast<uint64_t(STDMETHODCALLTYPE*)(void*)>(Vt(s_gameInput)[kGetCurrentTimestamp])(s_gameInput); }

    bool CurrentState(void* device, MouseState& out)
    {
        using GetReadingFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t, void*, void**);
        void* reading = nullptr;
        if (FAILED(reinterpret_cast<GetReadingFn>(Vt(s_gameInput)[kGetCurrentReading])(s_gameInput, kKindMouse, device, &reading)) || !reading)
            return false;
        const bool ok = oGetMouseState(reading, &out);
        static_cast<IUnknown*>(reading)->Release();
        return ok;
    }

    void BeginInterval(Device& d, uint64_t t, MouseState& real)
    {
        if (d.count == Count(d.iv))
        {
            // The oldest interval leaves the list: its movement becomes part of the base.
            for (int k = 0; k < kCounters; ++k) d.base[k] += d.iv[0].off[k];
            memmove(&d.iv[0], &d.iv[1], sizeof(Interval) * (d.count - 1));
            --d.count;
        }
        Interval& iv = d.iv[d.count++];
        iv = {};
        iv.t0 = t;
        int64_t* f[kCounters];
        Counters(real, f);
        for (int k = 0; k < kCounters; ++k) iv.open[k] = *f[k];
        iv.absX = real.absX, iv.absY = real.absY;
    }

    Device& FindDevice(void* device, const MouseState& real)
    {
        for (int i = 0; i < s_deviceCount; ++i)
            if (s_devices[i].device == device) return s_devices[i];
        Device& d = s_devices[s_deviceCount < Count(s_devices) ? s_deviceCount++ : Count(s_devices) - 1];
        d = {};
        d.device = device;
        d.last = real;
        if (s_menu) BeginInterval(d, s_menuStart, d.last); // first seen during the menu: hold from here
        return d;
    }

    void Adjust(const Device& d, uint64_t ts, MouseState& m)
    {
        int64_t* f[kCounters];
        Counters(m, f);
        int64_t cum[kCounters];
        memcpy(cum, d.base, sizeof cum);
        for (int i = 0; i < d.count; ++i)
        {
            const Interval& iv = d.iv[i];
            if (ts <= iv.t0) break;
            if (!iv.closed || ts <= iv.t1)
            {
                for (int k = 0; k < kCounters; ++k) *f[k] = iv.open[k] - cum[k];
                m.absX = iv.absX, m.absY = iv.absY;
                m.buttons = 0;
                return;
            }
            for (int k = 0; k < kCounters; ++k) cum[k] += iv.off[k];
        }
        for (int k = 0; k < kCounters; ++k) *f[k] -= cum[k];
    }

    // Clicks for CPS Counter, Keystrokes and the crosshair: the game never gets raw mouse messages in 1.26. One mouse can
    // show up as several devices: a button counts as down while any of them has it down.
    void TrackButtons(Device& d, uint64_t ts, uint32_t buttons)
    {
        // Only clicks at the world count, like the keys' animation: not another window's, the chat's or the inventory's.
        const bool away = !s_focused || ts <= s_focusSince;
        if (away || State::gameCursorVisible)
        {
            if (away && d.last.buttons & ~d.ignored & 3) ++s_elsewhere;
            d.ignored = d.last.buttons;
        }
        else d.ignored &= d.last.buttons;
        d.buttons = buttons & ~d.ignored;
        uint32_t all = 0;
        for (int i = 0; i < s_deviceCount; ++i) all |= s_devices[i].buttons;
        for (int b = 0; b < 2; ++b) // GameInputMouseLeftButton 1, RightButton 2
        {
            const bool down = all >> b & 1;
            if (down == State::mouseDown[b].exchange(down) || !down) continue;
            Input::RecordClick(b);
            static bool logged = false;
            if (!logged) logged = true, Log("gameinput: first click");
        }
        // Middle and side buttons are keys (GameInputMouseMiddleButton 4, Button4 8, Button5 16).
        uint32_t real = 0;
        for (int i = 0; i < s_deviceCount; ++i) real |= s_devices[i].last.buttons;
        for (const auto [bit, vk] : {std::pair{4u, VK_MBUTTON}, {8u, VK_XBUTTON1}, {16u, VK_XBUTTON2}})
        {
            if ((all ^ s_keys) & bit)
            {
                s_keys ^= bit;
                Input::MouseKey(vk, all & bit, true);
#ifdef CLAWZ_DEV
                Log("gameinput: mouse key %d %s", vk, all & bit ? "down" : "up");
#endif
            }
            else if (!(real & bit) && !away && !s_menu && !State::gameCursorVisible) State::keyDown[vk] = false; // pressed on a screen, released here
        }
    }

    bool STDMETHODCALLTYPE hkGetMouseState(void* self, MouseState* out)
    {
        const bool ok = oGetMouseState(self, out);
        if (!ok || !out) return ok;
        const uint64_t ts = reinterpret_cast<uint64_t(STDMETHODCALLTYPE*)(void*)>(Vt(self)[kGetTimestamp])(self);
        IUnknown* device = nullptr;
        reinterpret_cast<void(STDMETHODCALLTYPE*)(void*, IUnknown**)>(Vt(self)[kGetDevice])(self, &device);
        if (device) device->Release(); // GameInput keeps its devices: the pointer stays a valid key
        std::lock_guard lock(s_mutex);
        Device& d = FindDevice(device, *out);
        d.last = *out;
        Adjust(d, ts, *out);
        if (ts > d.lastTs)
        {
            // Scroll-to-zoom: the notches go to State::zoomWheel (WHEEL_DELTA units) and the game's
            // wheel stays put, so the hotbar doesn't scroll while zooming.
            const int64_t delta = d.lastTs ? out->wheelY - d.lastWheel : 0; // a new device: its counter may be anywhere
            if (State::zoomScroll && !s_menu && s_focused && ts > s_focusSince)
            {
                if (delta)
                {
                    static bool logged = false;
                    if (!logged) logged = true, Log("gameinput: wheel step %lld", delta);
                    // Whole notches may come as 1 instead of 120 (high-resolution wheels send less than 120).
                    const int notches = int(std::llabs(delta) < 10 ? delta * WHEEL_DELTA : delta);
                    State::zoomWheel += notches; // Zoom
                }
                d.base[3] += delta;
                out->wheelY -= delta;
            }
            d.lastTs = ts;
            d.lastWheel = out->wheelY;
            TrackButtons(d, ts, out->buttons); // none while the menu is open
        }
        return ok;
    }

    // The game reads the keyboard from window messages (input.cpp blocks those); these only matter if
    // it ever polls GameInput keys too.
    uint32_t STDMETHODCALLTYPE hkGetKeyCount(void* self)
    {
        const uint32_t n = oGetKeyCount(self);
        return State::open ? 0 : n;
    }

    uint32_t STDMETHODCALLTYPE hkGetKeyState(void* self, uint32_t count, void* states)
    {
        const uint32_t n = oGetKeyState(self, count, states);
        return State::open ? 0 : n;
    }

    void SetFocus(bool focused, uint64_t now) // s_mutex held
    {
        s_focused = focused;
        if (focused) s_focusSince = now;
        else // a button held right now is released somewhere else
        {
            for (int i = 0; i < s_deviceCount; ++i) s_devices[i].buttons = 0, s_devices[i].ignored = s_devices[i].last.buttons;
            for (auto& down : State::mouseDown) down = false;
            s_keys = 0; // State::ReleaseKeys has let go of them
        }
    }

    template <class T>
    bool Hook(void* target, void* detour, T& original)
    {
        return MH_CreateHook(target, detour, reinterpret_cast<void**>(&original)) == MH_OK && MH_EnableHook(target) == MH_OK;
    }
}

namespace GameInputHooks
{
#ifdef CLAWZ_HOST
    // Two mice (the same clicks on both) walked reading by reading like the game does; the test host has no GameInput.
    void TestClicks()
    {
        static MouseState state;
        static uint64_t time;
        static void* device;
        struct Fake { void** vt; };
        static void* noRelease[3] = {nullptr, nullptr, reinterpret_cast<void*>(+[](void*) -> ULONG { return 1; })};
        static Fake mice[2] = {{noRelease}, {noRelease}};
        static void* reading[16];
        reading[kGetTimestamp] = reinterpret_cast<void*>(+[](void*) { return time; });
        reading[kGetDevice] = reinterpret_cast<void*>(+[](void*, void** out) { *out = device; });
        oGetMouseState = [](void*, MouseState* out) { *out = state; return true; };
        static Fake self{reading};
        const auto read = [](uint32_t buttons) {
            ++time, state.buttons = buttons;
            for (Fake& m : mice)
            {
                device = &m;
                MouseState out;
                hkGetMouseState(&self, &out);
            }
        };
        const auto focus = [](bool on) {
            std::lock_guard lock(s_mutex);
            SetFocus(on, time);
        };
        focus(true);
        const bool cursor = State::gameCursorVisible.exchange(false);
        for (int click = 0; click < 7; ++click)
            for (uint32_t buttons : {1u, 1u, 0u, 2u, 0u})
            {
                if (click >= 5 && buttons == 2) continue; // 7 left, 5 right
                read(buttons);
            }
        // Another window in front: nothing of this counts, nor does what is still held when the game is back.
        read(1); // the 8th left click, held while switching
        focus(false);
        const bool released = !State::mouseDown[0];
        for (uint32_t buttons : {1u, 0u, 1u, 0u, 2u, 0u, 1u}) read(buttons);
        const bool quiet = !State::mouseDown[0] && !State::mouseDown[1];
        focus(true);
        read(1), read(0);
        const int left = Input::Cps(0), right = Input::Cps(1);
        read(2); // counts again
        const bool again = State::mouseDown[1] && Input::Cps(1) == right + 1;
        read(0);
        // The chat or the inventory: the same.
        State::gameCursorVisible = true;
        for (uint32_t buttons : {1u, 0u, 2u, 0u, 1u}) read(buttons);
        const bool screen = !State::mouseDown[0] && Input::Cps(0) == left && Input::Cps(1) == right + 1;
        State::gameCursorVisible = false;
        read(1);
        const bool held = !State::mouseDown[0] && Input::Cps(0) == left;
        read(0);
        // Side buttons as keys: down while held, both mice as one; not on a screen, not held into the world.
        const auto side = [] { return bool(State::keyDown[VK_XBUTTON1]); };
        read(8);
        bool keys = side();
        read(0), keys = keys && !side();
        State::gameCursorVisible = true, read(8), keys = keys && !side();
        State::gameCursorVisible = false, read(8), keys = keys && !side();
        read(0), read(8), keys = keys && side();
        read(0);
        Log("test: mouse keys %d", int(keys));
        State::gameCursorVisible = cursor;
        Log("test: chat: quiet %d, held click ignored %d", int(screen), int(held));
        Log("test: other window: %d left, %d right (8 and 5 expected), released %d, quiet %d, counts again %d", left, right, int(released), int(quiet), int(again));
        Log("test: clicks %d left, %d right (8 and 6 expected), down %d %d", Input::Cps(0), Input::Cps(1), int(State::mouseDown[0]), int(State::mouseDown[1]));
    }
#endif
    bool TryInstall()
    {
        if (s_hooked) return true;
        HMODULE dll = GetModuleHandleW(L"GameInputRedist.dll");
        if (!dll) return false;
        using CreateFn = HRESULT(WINAPI*)(IUnknown**);
        auto create = reinterpret_cast<CreateFn>(GetProcAddress(dll, "GameInputCreate"));
        IUnknown* legacy = nullptr;
        if (!create || FAILED(create(&legacy)) || !legacy) return false;
        void* gameInput = nullptr;
        HRESULT hr = legacy->QueryInterface(kIidGameInputV2, &gameInput);
        legacy->Release();
        if (FAILED(hr) || !gameInput) return false;

        // A reading exists once the mouse moved / a key was pressed since the game started.
        using GetReadingFn = HRESULT(STDMETHODCALLTYPE*)(void*, uint32_t, void*, void**);
        void* reading = nullptr;
        hr = reinterpret_cast<GetReadingFn>(Vt(gameInput)[kGetCurrentReading])(gameInput, kKindMouse | kKindKeyboard, nullptr, &reading);
        bool ok = false;
        if (SUCCEEDED(hr) && reading)
        {
            void** rvt = Vt(reading);
            ok = Hook(rvt[kGetMouseState], &hkGetMouseState, oGetMouseState) && Hook(rvt[kGetKeyCount], &hkGetKeyCount, oGetKeyCount) &&
                 Hook(rvt[kGetKeyState], &hkGetKeyState, oGetKeyState);
            static_cast<IUnknown*>(reading)->Release();
            Log("gameinput: reading hooks %s (GetMouseState %p)", ok ? "installed" : "FAILED", rvt[kGetMouseState]);
        }
        if (ok) s_gameInput = gameInput;
        else static_cast<IUnknown*>(gameInput)->Release();
        s_hooked = ok;
        return ok;
    }

    bool Reading() { return s_hooked; }

    void OnFocus(bool focused)
    {
        std::lock_guard lock(s_mutex);
        if (focused == s_focused) return;
        SetFocus(focused, s_hooked ? Now() : 0);
        if (focused && s_hooked)
            for (int i = 0; i < s_deviceCount; ++i)
                if (MouseState real; CurrentState(s_devices[i].device, real)) s_devices[i].ignored = real.buttons;
#ifdef CLAWZ_DEV
        Log("gameinput: window %s, clicks counted %u left %u right, in other windows %d", focused ? "in front" : "left", Input::Clicks(0), Input::Clicks(1), s_elsewhere);
#endif
    }

    void OnMenu(bool open)
    {
        if (!s_hooked) return;
        std::lock_guard lock(s_mutex);
        if (open == s_menu) return;
        s_menu = open;
        const uint64_t t = Now();
        if (open) s_menuStart = t;
        for (int i = 0; i < s_deviceCount; ++i)
        {
            Device& d = s_devices[i];
            MouseState real = d.last;
            CurrentState(d.device, real);
            if (open)
            {
                BeginInterval(d, t, real);
                continue;
            }
            if (!d.count || d.iv[d.count - 1].closed) continue;
            Interval& iv = d.iv[d.count - 1];
            int64_t* f[kCounters];
            Counters(real, f);
            for (int k = 0; k < kCounters; ++k) iv.off[k] = *f[k] - iv.open[k];
            iv.t1 = t;
            iv.closed = true;
        }
        Log("gameinput: menu %s (%d mouse devices)", open ? "held" : "released", s_deviceCount);
    }
}
