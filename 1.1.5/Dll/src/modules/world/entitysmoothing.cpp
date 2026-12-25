// Entity Smoothing: more interpolation steps for network movement of other entities (Mob::lerpTo hook).
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Entity Smoothing
    // Mob::lerpTo(this, Vec3* pos, Vec2* rot, int steps) (Mob vtable[26], 1.1.5.0 @ 0x140A19DF0) stores
    // the network target at +0x1110 and steps at +0x1124; each tick Mob::aiStep moves 1/steps of the
    // remaining distance (snap at 1). Movement packets pass 3 steps (0.15 s); more steps glide between
    // sparse server updates instead of jumping, at the cost of showing others slightly behind.
    class EntitySmoothing : public Module
    {
    public:
        EntitySmoothing()
            : Module("Entity Smoothing", "Smooths jumpy player and mob movement on laggy servers", Category::Misc)
        {
            settings.push_back(Setting::MakeSlider("Smoothness", 3.f, 1.f, 10.f, "%.0f"));
        }
        int Steps() const { return 3 + static_cast<int>(settings[0].value + 0.5f); }
    };
    EntitySmoothing* s_smoothing;
    void* s_localPlayerVTable;

    using LerpToFn = void(__fastcall*)(void* mob, const float* pos, const float* rot, int steps);
    LerpToFn oLerpTo;
    void __fastcall hkLerpTo(void* mob, const float* pos, const float* rot, int steps)
    {
        // Only network movement (3 steps) of other entities; never our own player's corrections.
        if (steps == 3 && s_smoothing && s_smoothing->enabled && *static_cast<void**>(mob) != s_localPlayerVTable)
            steps = s_smoothing->Steps();
        oLerpTo(mob, pos, rot, steps);
    }
}

Module* CreateEntitySmoothing()
{
    s_smoothing = new EntitySmoothing();
    s_localPlayerVTable = Game::FindVTable(".?AVLocalPlayer@@");
    uint8_t* lerpTo = Modules::FindPattern("8B 02 89 81 10 11 00 00 8B 42 04 89 81 14 11 00 00 8B 42 08 89 81 18 11 00 00");
    s_smoothing->available = s_localPlayerVTable && Hook(lerpTo, &hkLerpTo, reinterpret_cast<void**>(&oLerpTo), "Mob::lerpTo");
    return s_smoothing;
}
