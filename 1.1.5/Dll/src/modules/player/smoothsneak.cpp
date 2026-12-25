// Smooth Sneak: the camera glides down and up when you sneak, like newer Bedrock, instead of jumping.
// Camera setup 0x1405BA7E0 adds 0.125 to its eye drop (xmm12) when isSneaking (vtable +0x250) is true:
//   call [rax+0x250]; test al,al; je +9; addss xmm12,[rip+0.125]   (19 bytes @0x1405BA8F3)
// The patch replaces that with  mov rax,&s_drop; addss xmm12,[rax]  (rax was the call's return value,
// free here), and s_drop eases toward 0.125 / 0 every frame.
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    float s_drop = 0.f; // read by the patched camera code

    class SmoothSneak : public Module
    {
    public:
        SmoothSneak() : Module("Smooth Sneak", "The camera glides down when you sneak instead of snapping", Category::Player)
        {
            settings.push_back(Setting::MakeSlider("Speed", 1.f, 0.25f, 3.f, "%.2fx").Desc("How fast the camera moves down and back up"));
        }

        uint8_t* site = nullptr;
        std::vector<uint8_t> original;

        void OnEnable() override
        {
            if (!site) return;
            s_drop = Game::Sneaking(Game::LocalPlayer()) ? kDrop : 0.f;
            std::vector<uint8_t> patch(original.size(), 0x90);
            const uint64_t at = reinterpret_cast<uint64_t>(&s_drop);
            patch[0] = 0x48, patch[1] = 0xB8; // mov rax, imm64
            memcpy(&patch[2], &at, 8);
            const uint8_t addss[] = {0xF3, 0x44, 0x0F, 0x58, 0x20}; // addss xmm12, [rax]
            memcpy(&patch[10], addss, sizeof addss);
            Modules::WriteBytes(site, patch);
        }
        void OnDisable() override
        {
            if (site) Modules::WriteBytes(site, original);
        }
        void OnFrame() override
        {
            const float target = Game::Sneaking(Game::LocalPlayer()) ? kDrop : 0.f;
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            // Exponential ease: ~95% of the way in 0.2 s at 1x.
            s_drop += (target - s_drop) * (1.f - std::exp(-dt * 15.f * settings[0].value));
            if (std::fabs(target - s_drop) < 1e-4f) s_drop = target;
        }

    private:
        static constexpr float kDrop = 0.125f; // vanilla sneak eye drop
    };
}

Module* CreateSmoothSneak()
{
    auto* m = new SmoothSneak();
    if (uint8_t* p = Modules::FindPattern("FF 90 50 02 00 00 84 C0 74 09 F3 44 0F 58 25 ?? ?? ?? ?? F3 0F 10 86 A0 00 00 00"))
    {
        m->site = p;
        m->original.assign(p, p + 19);
    }
    m->available = m->site != nullptr;
    Log("smoothsneak: camera sneak site %p", m->site);
    return m;
}
