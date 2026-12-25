// Viewmodel: moves/rotates/scales the first-person hand matrix (bobHurt hook at the hand-pass call sites).
// The same hook gives World the frame's partial tick (world shapes interpolate with it).
#include "common.h"
#include "world.h"
#include <intrin.h>

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Viewmodel
    // The first-person hand pass (@0x140356670) pushes the hand matrix, calls bobHurt(self, mat4*, a)
    // on it, then renders arm + item. Hooking bobHurt and checking the return address (the hand-pass
    // call site; bobHurt is also used for the camera) gives exactly the hand matrix: M = M * T*Ry*Rx*Rz*S.
    class Viewmodel : public Module
    {
    public:
        Viewmodel() : Module("Viewmodel", "Move, rotate and scale your hand and held item", Category::Player)
        {
            settings.push_back(Setting::MakeSlider("Position X", 0.f, -1.5f, 1.5f, "%.2f").In("POSITION", "X"));
            settings.push_back(Setting::MakeSlider("Position Y", 0.f, -1.5f, 1.5f, "%.2f").In("POSITION", "Y"));
            settings.push_back(Setting::MakeSlider("Position Z", 0.f, -1.5f, 1.5f, "%.2f").In("POSITION", "Z"));
            settings.push_back(Setting::MakeSlider("Rotation X", 0.f, -180.f, 180.f, "%.0f°").In("ROTATION", "X"));
            settings.push_back(Setting::MakeSlider("Rotation Y", 0.f, -180.f, 180.f, "%.0f°").In("ROTATION", "Y"));
            settings.push_back(Setting::MakeSlider("Rotation Z", 0.f, -180.f, 180.f, "%.0f°").In("ROTATION", "Z"));
            settings.push_back(Setting::MakeSlider("Scale", 1.f, 0.3f, 2.f, "%.2fx").In("SIZE", "Scale"));
        }

        void Apply(float* m) const
        {
            constexpr float kDeg = 3.14159265f / 180.f;
            const auto mul = Mul4;
            const float x = settings[3].value * kDeg, y = settings[4].value * kDeg, z = settings[5].value * kDeg, s = settings[6].value;
            const float cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y), cz = std::cos(z), sz = std::sin(z);
            const float t[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, settings[0].value, settings[1].value, settings[2].value, 1};
            const float ry[16] = {cy, 0, -sy, 0, 0, 1, 0, 0, sy, 0, cy, 0, 0, 0, 0, 1};
            const float rx[16] = {1, 0, 0, 0, 0, cx, sx, 0, 0, -sx, cx, 0, 0, 0, 0, 1};
            const float rz[16] = {cz, sz, 0, 0, -sz, cz, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            const float sc[16] = {s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, 0, 0, 0, 1};
            // Rotate and scale around the held item's usual spot (first-person right-hand offset, GL
            // view space: x right, y up, -z forward), not around the camera.
            const float px = 0.56f, py = -0.52f, pz = -0.72f;
            const float toPivot[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, px, py, pz, 1};
            const float fromPivot[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -px, -py, -pz, 1};
            float a[16];
            mul(t, toPivot, a);
            mul(a, ry, a);
            mul(a, rx, a);
            mul(a, rz, a);
            mul(a, sc, a);
            mul(a, fromPivot, a);
            mul(m, a, m);
        }
    };
    Viewmodel* s_viewmodel;
    // Return addresses of both hand passes' bobHurt calls (the game draws the arm in two passes;
    // moving only one leaves a second, unmoved arm).
    void* s_handPassReturn;
    void* s_handPassReturn2;

    using BobHurtFn = void(__fastcall*)(void* self, float* matrix, float partialTick);
    BobHurtFn oBobHurt;
    void __fastcall hkBobHurt(void* self, float* matrix, float partialTick)
    {
        oBobHurt(self, matrix, partialTick);
        World::SetPartialTick(partialTick);
        if (!s_viewmodel || !s_viewmodel->enabled || !matrix) return;
        void* from = _ReturnAddress();
        if (from == s_handPassReturn || from == s_handPassReturn2) s_viewmodel->Apply(matrix);
    }
}

Module* CreateViewmodel()
{
    s_viewmodel = new Viewmodel();
    uint8_t* bobHurt = Modules::FindPattern("48 89 5C 24 08 57 48 83 EC 70 48 8B 81 30 14 00 00 48 8B FA 0F 29 74 24");
    if (uint8_t* site = Modules::FindPattern("48 81 C1 18 09 00 00 0F 28 D6 48 8B 54 24 28 E8 ?? ?? ?? ?? 49 8B 06"))
        s_handPassReturn = site + 20; // right after the 5-byte call at +15
    if (uint8_t* site = Modules::FindPattern("48 81 C1 18 09 00 00 0F 28 D6 48 8B 55 87 E8 ?? ?? ?? ?? 48 8B 06"))
        s_handPassReturn2 = site + 19; // second hand pass: call at +14
    Log("viewmodel: hand passes %p / %p", s_handPassReturn, s_handPassReturn2);
    s_viewmodel->available = s_handPassReturn && Hook(bobHurt, &hkBobHurt, reinterpret_cast<void**>(&oBobHurt), "bobHurt (viewmodel)");
    return s_viewmodel;
}
