// Entity Smoothing: more interpolation steps for network movement of other entities. The core of the 1.26
// lerpTo (EntityContext* = Actor +8, Vec3* pos, Vec2* rot, int steps, bool flag) fills the actor's
// MovementInterpolatorComponent; the caller passes at least 3 steps (0.15 s). More steps glide between sparse
// server updates instead of jumping, at the cost of showing others slightly behind. Flagged calls and the
// local player's corrections are left alone.
#include "common.h"
#include "sigs.h"

namespace
{
    using namespace ModuleUtil;

    class EntitySmoothing : public Module
    {
    public:
        EntitySmoothing() : Module("Entity Smoothing", "Smooths jumpy player and mob movement on laggy servers", Category::Misc)
        {
            settings.push_back(Setting::MakeSlider("Smoothness", 3.f, 1.f, 10.f, "%.0f"));
        }
        int Steps() const { return 3 + static_cast<int>(settings[0].value + 0.5f); }
    };
    EntitySmoothing* s_smoothing;
    std::atomic<int> s_raised = 0;

    using LerpToFn = void(__fastcall*)(void* context, const float* pos, const float* rot, uintptr_t steps, uint8_t flag);
    LerpToFn oLerpTo;
    void __fastcall hkLerpTo(void* context, const float* pos, const float* rot, uintptr_t steps, uint8_t flag)
    {
        if (steps == 3 && !flag && s_smoothing && s_smoothing->enabled && reinterpret_cast<uintptr_t>(context) != Game::LocalPlayer() + 8)
        {
            steps = s_smoothing->Steps();
            if (s_raised.fetch_add(1) == 0) Log("entitysmoothing: first network move raised to %d steps", static_cast<int>(steps));
        }
        oLerpTo(context, pos, rot, steps, flag);
    }
}

Module* CreateEntitySmoothing()
{
    s_smoothing = new EntitySmoothing();
    s_smoothing->available = Hook(Sigs::Resolve(Sigs::MovementLerpTo), &hkLerpTo, reinterpret_cast<void**>(&oLerpTo), "movement lerpTo");
    return s_smoothing;
}
