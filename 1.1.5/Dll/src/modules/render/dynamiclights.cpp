// Dynamic Lights: holding a torch, lava bucket, glowstone... lights up the world around you (a point
// light at the camera, drawn by gfx/post.* from the world depth).
#include "common.h"
#include "post.h"
#include <cctype>

namespace
{
    using namespace ModuleUtil;

    // Light items by name fragment: level (0..15, like block light) and color.
    struct Source { const char* name; float level; float rgb[3]; };
    const Source kSources[] = {
        {"redstone_torch", 7, {1.00f, 0.30f, 0.18f}}, {"soul", 10, {0.45f, 0.85f, 1.00f}},
        {"torch", 14, {1.00f, 0.72f, 0.42f}},         {"lantern", 15, {1.00f, 0.80f, 0.55f}},
        {"glowstone_dust", 8, {1.00f, 0.86f, 0.55f}}, {"glowstone", 15, {1.00f, 0.86f, 0.58f}},
        {"lit_pumpkin", 15, {1.00f, 0.70f, 0.35f}},   {"jack_o_lantern", 15, {1.00f, 0.70f, 0.35f}},
        {"sealantern", 15, {0.75f, 0.92f, 1.00f}},    {"sea_lantern", 15, {0.75f, 0.92f, 1.00f}},
        {"lava", 15, {1.00f, 0.55f, 0.22f}},          {"beacon", 15, {0.80f, 0.95f, 1.00f}},
        {"end_rod", 14, {0.95f, 0.92f, 1.00f}},       {"blaze_rod", 10, {1.00f, 0.65f, 0.25f}},
        {"blaze_powder", 8, {1.00f, 0.65f, 0.25f}},   {"magma", 6, {1.00f, 0.45f, 0.18f}},
        {"fire_charge", 8, {1.00f, 0.55f, 0.22f}},    {"nether_star", 10, {0.95f, 0.95f, 1.00f}},
        {"ender_eye", 4, {0.40f, 1.00f, 0.75f}},      {"experience_bottle", 6, {0.70f, 1.00f, 0.40f}},
    };

    const Source* Find(const char* id)
    {
        char lower[64];
        size_t n = 0;
        for (; id[n] && n + 1 < sizeof lower; ++n) lower[n] = static_cast<char>(tolower(static_cast<unsigned char>(id[n])));
        lower[n] = 0;
        for (const Source& s : kSources)
            if (strstr(lower, s.name)) return &s;
        return nullptr;
    }

    class DynamicLights : public Module
    {
    public:
        enum { kStrength, kRange, kColor, kCustom, kFlicker };
        DynamicLights() : Module("Dynamic Lights", "Torches, lava and glowstone light up the world while you hold them", Category::Render)
        {
            settings.push_back(Setting::MakeSlider("Brightness", 100.f, 20.f, 200.f, "%.0f%%"));
            settings.push_back(Setting::MakeSlider("Range", 100.f, 50.f, 200.f, "%.0f%%"));
            settings.push_back(Setting::MakeChoice("Color", 0, {"Item", "Custom"}));
            settings.push_back(Setting::MakeColor("Light color", IM_COL32(255, 184, 107, 255)).Under(kColor, 1));
            settings.push_back(Setting::MakeToggle("Flicker", true));
        }

        void OnFrame() override
        {
            // The held item, polled a few times a second (item names don't change mid-frame).
            const double now = Seconds();
            if (now - polled > 0.1)
            {
                polled = now;
                char id[64] = {};
                const Source* s = Game::HeldItem(id, sizeof id) ? Find(id) : nullptr;
                if (s) current = *s;
                target = s ? 1.f : 0.f;
            }
            const float dt = static_cast<float>(std::clamp(now - last, 0.0, 0.1));
            last = now;
            shown += (target - shown) * (1.f - std::exp(-dt * 10.f));
            if (shown < 0.002f) return;

            Post::Light l;
            const ImVec4 custom = ImGui::ColorConvertU32ToFloat4(settings[kCustom].color);
            for (int i = 0; i < 3; ++i) l.color[i] = settings[kColor].choice == 1 ? (&custom.x)[i] : current.rgb[i];
            l.strength = std::min(shown * settings[kStrength].value / 100.f, 2.f);
            // Block light reaches level blocks; the visible glow a bit less.
            l.radius = current.level * settings[kRange].value / 100.f;
            l.flicker = settings[kFlicker].on ? 1.f : 0.f;
            Post::SetLight(l);
        }

        void OnDisable() override { target = shown = 0.f; }

    private:
        Source current = kSources[2];
        double polled = 0, last = 0;
        float target = 0.f, shown = 0.f;
    };
}

Module* CreateDynamicLights() { return new DynamicLights(); }
