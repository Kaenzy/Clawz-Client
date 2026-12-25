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
    };
    template <class T, size_t N> constexpr int Count(T (&)[N]) { return static_cast<int>(N); }

    std::mutex s_mutex;
    void* s_gameInput = nullptr; // kept while hooked: OnMenu reads timestamps and current states through it
    Device s_devices[8];
    int s_deviceCount = 0;
    bool s_menu = false;
    uint64_t s_menuStart = 0;
    bool s_hooked = false;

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
    void TrackButtons(Device& d, uint32_t buttons)
    {
        d.buttons = buttons;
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
            if (State::zoomScroll && !s_menu)
            {
                const int64_t delta = out->wheelY - d.lastWheel;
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
            TrackButtons(d, out->buttons); // none while the menu is open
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
        for (int click = 0; click < 7; ++click)
            for (uint32_t buttons : {1u, 1u, 0u, 2u, 0u})
            {
                if (click >= 5 && buttons == 2) continue; // 7 left, 5 right
                ++time, state.buttons = buttons;
                for (Fake& m : mice)
                {
                    device = &m;
                    MouseState out;
                    hkGetMouseState(&self, &out);
                }
            }
        Log("test: clicks %d left, %d right (7 and 5 expected), down %d %d", Input::Cps(0), Input::Cps(1), int(State::mouseDown[0]), int(State::mouseDown[1]));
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
