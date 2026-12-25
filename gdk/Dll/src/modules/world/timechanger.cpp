// Time Changer: Dimension::getTimeOfDay(dimension, int time, float partial) returns the chosen time for
// the client (render and client tick threads); the singleplayer server keeps the real time.
#include "common.h"
#include "camera.h"
#include "sigs.h"

namespace
{
    using namespace ModuleUtil;

    class TimeChanger : public Module
    {
    public:
        TimeChanger() : Module("Time Changer", "Changes how the sky and lighting look, not the real time", Category::World)
        {
            settings.push_back(Setting::MakeChoice("Time", 1, {"Morning", "Noon", "Sunset", "Night", "Midnight"}));
        }
        void OnEnable() override { ticks = -1.f; }
        void OnFrame() override
        {
            static const float kTicks[] = {1000.f, 6000.f, 12000.f, 14000.f, 18000.f};
            const float target = kTicks[std::clamp(settings[0].choice, 0, 4)];
            ticks = ticks < 0.f ? target : Approach(ticks, target, 9000.f); // glide between presets
            shown = static_cast<int>(ticks);
        }
        std::atomic<int> shown = 6000;

    private:
        float ticks = -1.f;
    };
    TimeChanger* s_time;

    using TimeOfDayFn = float(__fastcall*)(void* dimension, int time, float partialTick);
    TimeOfDayFn oTimeOfDay;
    float __fastcall hkTimeOfDay(void* dimension, int time, float partialTick)
    {
        const DWORD thread = GetCurrentThreadId();
        if (s_time && s_time->enabled && (thread == Camera::RenderThread() || thread == Game::ClientTickThread()))
            return oTimeOfDay(dimension, s_time->shown, 0.f);
        return oTimeOfDay(dimension, time, partialTick);
    }
}

Module* CreateTimeChanger()
{
    s_time = new TimeChanger();
    s_time->available = Hook(Sigs::Resolve(Sigs::DimensionGetTimeOfDay), &hkTimeOfDay, reinterpret_cast<void**>(&oTimeOfDay), "Dimension::getTimeOfDay");
    return s_time;
}
