// Time Changer: Dimension::getTimeOfDay(this, int time, float partialTick) @0x140B909B0, render thread only.
#include "common.h"
#include "camera.h"

extern std::atomic<int> g_renderWorldTime;
extern std::atomic<float> g_renderWorldPartial;
extern std::atomic<int> g_levelWorldTime;
extern std::atomic<unsigned long long> g_renderTimeCall;

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Time Changer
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
#ifdef CLAWZ_DEV
            if (pinned >= 0.f)
            {
                ticks = pinned += step;
                g_renderWorldTime = Ticks(), g_renderWorldPartial = Partial();
                return;
            }
#endif
            static const float kTicks[] = {1000.f, 6000.f, 12000.f, 14000.f, 18000.f};
            const float target = kTicks[std::clamp(settings[0].choice, 0, 4)];
            ticks = ticks < 0.f ? target : Approach(ticks, target, 9000.f); // glide between presets
            // Also when the game skips its render-thread time call (under water there is no sky pass): the
            // shader pack's sun and lighting follow this value.
            g_renderWorldTime = Ticks(), g_renderWorldPartial = 0.f;
        }
        int Ticks() const { return static_cast<int>(ticks < 0.f ? 6000.f : ticks); }

#ifdef CLAWZ_DEV
        float Partial() const { return pinned >= 0.f ? pinned - floorf(pinned) : 0.f; }
        float pinned = -1.f, step = 0.f; // clawz.page "time:<ticks>[,<ticks per frame>]" (-1 = the chosen preset)
#else
        float Partial() const { return 0.f; }
#endif

    private:
        float ticks = -1.f;
    };
    TimeChanger* s_time;

    using TimeOfDayFn = float(__fastcall*)(void* dimension, int time, float partialTick);
    TimeOfDayFn oTimeOfDay;

    // Only calls from the render thread (sky, lighting) see the custom time; game logic running on
    // other threads (e.g. the singleplayer server) keeps the real time.
    float __fastcall hkTimeOfDay(void* dimension, int time, float partialTick)
    {
        const bool render = GetCurrentThreadId() == Camera::RenderThread();
        if (render) g_renderTimeCall = GetTickCount64();
        else g_levelWorldTime = time;
        if (s_time && s_time->enabled && render)
        {
            g_renderWorldTime = s_time->Ticks(), g_renderWorldPartial = s_time->Partial();
            return oTimeOfDay(dimension, s_time->Ticks(), s_time->Partial());
        }
        if (render) g_renderWorldTime = time, g_renderWorldPartial = std::clamp(partialTick, 0.f, 1.f);
        return oTimeOfDay(dimension, time, partialTick);
    }
}

// Level time (ticks) the last rendered frame used, Time Changer included; -1 before a world rendered.
std::atomic<int> g_renderWorldTime = -1;
// Partial tick of that call (0..1): the sun moves smoothly between ticks like Java's celestial angle.
std::atomic<float> g_renderWorldPartial = 0.f;
// Level time seen by other threads (game logic), and when the render thread last asked (GetTickCount64): under
// water the render thread stops asking, so the pack falls back to the level time.
std::atomic<int> g_levelWorldTime = -1;
std::atomic<unsigned long long> g_renderTimeCall = 0;

Module* CreateTimeChanger()
{
    s_time = new TimeChanger();
    uint8_t* timeOfDay = Modules::FindPattern(
        "44 8B C2 B8 F1 19 76 05 F7 EA 0F 57 C0 C1 FA 09 8B C2 C1 E8 1F 03 D0 69 C2 C0 5D 00 00");
    s_time->available = Hook(timeOfDay, &hkTimeOfDay, reinterpret_cast<void**>(&oTimeOfDay), "Dimension::getTimeOfDay");
    return s_time;
}

#ifdef CLAWZ_DEV
void TimeChangerPin(float ticks, float step) // clawz.page "time:<ticks>[,<step>]": one exact time while the module is on, or a clock with equal steps
{
    if (!s_time) return;
    s_time->pinned = ticks, s_time->step = step;
    if (ticks >= 0.f && !s_time->enabled) Modules::SetEnabled(*s_time, true);
    if (ticks < 0.f && s_time->enabled) Modules::SetEnabled(*s_time, false);
}
#endif
