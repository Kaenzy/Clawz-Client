// Unlock FPS: settings only; dllmain's Present hook applies them (sync 0 + tearing, cap, frame latency).
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Unlock FPS (applied in dllmain's Present hook)
    class UnlockFps : public Module
    {
    public:
        UnlockFps() : Module("Unlock FPS", "Turns off VSync: more FPS and lower input delay", Category::Misc)
        {
            // A steady cap (e.g. 2-3x your monitor's refresh rate) feels smoother than unlimited FPS,
            // whose frame times swing a lot and starve the game's other threads.
            settings.push_back(Setting::MakeToggle("Limit FPS", true));
            settings.push_back(Setting::MakeSlider("Max FPS", 240.f, 30.f, 1000.f, "%.0f").Under(0));
            settings.push_back(Setting::MakeToggle("Low latency", true));
        }
        void OnFrame() override
        {
            State::vsyncOff = true;
            State::fpsLimit = settings[0].on ? settings[1].value : 0.f;
            State::lowLatency = settings[2].on;
        }
        void OnDisable() override
        {
            State::vsyncOff = false;
            State::fpsLimit = 0.f;
        }
    };
}

Module* CreateUnlockFps() { return new UnlockFps(); }
