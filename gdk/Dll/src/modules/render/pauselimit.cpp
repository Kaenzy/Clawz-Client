// Pause FPS Limit: the game keeps drawing the whole world at full speed behind its pause screen (measured on 1.26.71 at
// 80 chunks: about 9 CPU cores, the same without the client). While that screen is open and nobody is at the game
// (another window is in front, or no key, mouse or controller was touched for some seconds), dllmain's Present hook
// waits between frames. The first input brings the full speed back. Not while our menu is open.
#include "common.h"
#include "pauselimit.h"
#include <xinput.h>

namespace
{
    class PauseFpsLimit : public Module
    {
    public:
        PauseFpsLimit() : Module("Pause FPS Limit", "Fewer FPS while the game is paused and you are away: saves CPU and power", Category::Misc)
        {
            settings.push_back(Setting::MakeSlider("Max FPS", 30.f, 10.f, 120.f, "%.0f"));
            settings.push_back(Setting::MakeSlider("After", 10.f, 3.f, 60.f, "%.0f s").Desc("Without input. In another window: at once"));
            enabled = true; // on until the user switches it off
            switchAnim = 1.f;
        }
        void OnFrame() override { PauseLimit::fps = settings[0].value, PauseLimit::wait = settings[1].value; }
        void OnDisable() override { PauseLimit::fps = 0.f; }
    };

    // Controllers don't count for GetLastInputInfo. Asking for one that isn't there is slow, so only twice a second.
    bool ControllerUsed()
    {
        using Fn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
        static const Fn state = [] {
            const HMODULE dll = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return dll ? reinterpret_cast<Fn>(GetProcAddress(dll, "XInputGetState")) : nullptr;
        }();
        static ULONGLONG asked = 0;
        const ULONGLONG now = GetTickCount64();
        if (!state || now - asked < 500) return false;
        asked = now;
        for (DWORD i = 0; i < XUSER_MAX_COUNT; i++)
        {
            XINPUT_STATE s{};
            if (state(i, &s) != ERROR_SUCCESS) continue;
            const XINPUT_GAMEPAD& g = s.Gamepad;
            const auto far_ = [](SHORT v) { return v > 9000 || v < -9000; };
            if (g.wButtons || g.bLeftTrigger > 40 || g.bRightTrigger > 40 || far_(g.sThumbLX) || far_(g.sThumbLY) || far_(g.sThumbRX) || far_(g.sThumbRY)) return true;
        }
        return false;
    }
}

bool PauseLimit::Away(HWND game)
{
    static ULONGLONG controller = 0;
    const ULONGLONG now = GetTickCount64(), pretend = pretendInput;
    if (!pretend)
    {
        const HWND front = GetForegroundWindow();
        if (front != game && front != GetAncestor(game, GA_ROOT)) return true;
    }
    const ULONGLONG limit = static_cast<ULONGLONG>(wait * 1000.f);
    LASTINPUTINFO last{sizeof last};
    if (pretend ? now - pretend < limit : GetLastInputInfo(&last) && static_cast<DWORD>(now) - last.dwTime < limit) return false;
    if (ControllerUsed()) controller = now;
    return !controller || now - controller >= limit;
}

Module* CreatePauseFpsLimit() { return new PauseFpsLimit(); }
