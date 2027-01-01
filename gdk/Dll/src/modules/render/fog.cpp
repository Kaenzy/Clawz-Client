// Fog: distance and color of the world fog. 1.26 resolves the fog once per frame into the
// LevelRendererPlayer (its setupFog, Off::kSetupFogFirst): color RGBA +0x42C, start / end in blocks +0x43C / +0x440, render
// distance in blocks +0x414. Overridden right after that update, before the world renders; not after the base class's
// (LevelRendererCamera::setupFog), which it calls first: it limits start and end to the vanilla fog again after that. Short fog
// (end under 40% of the render distance: underwater, lava, powder snow, blindness) stays vanilla.
#include "common.h"
#include "fog.h"
#include "sigs.h"

namespace
{
    using namespace ModuleUtil;

    constexpr uintptr_t kColor = Off::kFogColor, kStart = Off::kFogStart, kEnd = Off::kFogEnd, kRenderDistance = Off::kFogRenderDistance;

    class Fog : public Module
    {
    public:
        Fog() : Module("Fog", "Move the fog closer, push it away or recolor it", Category::Render)
        {
            settings.push_back(Setting::MakeChoice("Distance", 1, {"Vanilla", "Custom", "No fog"})
                                   .Descs({"Fog as the game draws it", "Fog end in % of the render distance", "Clear view up to the render distance"}));
            settings.push_back(Setting::MakeSlider("Fog end", 60.f, 5.f, 100.f, "%.0f%%").Under(0, 1));
            settings.push_back(Setting::MakeSlider("Fade", 40.f, 0.f, 100.f, "%.0f%%").Under(0, 1));
            settings.push_back(Setting::MakeToggle("Custom color", false));
            settings.push_back(Setting::MakeColor("Color", IM_COL32(190, 210, 255, 255)).Under(3));
            settings.push_back(Setting::MakeToggle("Darker at night", true).Under(3).Desc("Follows the brightness of the game's own fog"));
            settings.push_back(Setting::MakeToggle("Rainbow", false).Under(3).Desc("Runs through all colors instead"));
            settings.push_back(Setting::MakeSlider("Rainbow speed", 30.f, 2.f, 100.f, "%.0f%%").Under(6));
            settings.push_back(Setting::MakeToggle("Keep water and lava fog", true));
        }

        void Apply(uintptr_t lrp) const
        {
            float rd = 0.f, end = 0.f;
            if (!Game::Read(lrp + kRenderDistance, rd) || !Game::Read(lrp + kEnd, end) || rd < 16.f) return;
            if (end < rd * 0.4f && settings[8].on) return;
            const int mode = settings[0].choice;
            if (mode == 1)
            {
                const float e = rd * settings[1].value / 100.f;
                Game::Write(lrp + kEnd, e);
                Game::Write(lrp + kStart, e * (1.f - settings[2].value / 100.f));
            }
            else if (mode == 2)
            {
                Game::Write(lrp + kStart, rd * 10.f);
                Game::Write(lrp + kEnd, rd * 11.f);
            }
            if (settings[3].on)
            {
                const uint32_t c = settings[6].on ? Rainbow(Now() * settings[7].value * 0.005f) : settings[4].color; // IM_COL32: R in the low byte
                float rgb[3] = {(c & 0xFF) / 255.f, ((c >> 8) & 0xFF) / 255.f, ((c >> 16) & 0xFF) / 255.f};
                float vanilla[3];
                if (settings[5].on && Game::Read(reinterpret_cast<const void*>(lrp + kColor), vanilla, sizeof vanilla))
                {
                    // The game's fog color is at its brightest around noon: its largest channel is the day factor.
                    const float day = std::clamp(std::max({vanilla[0], vanilla[1], vanilla[2]}), 0.f, 1.f);
                    for (float& v : rgb) v *= day;
                }
                Game::Write(reinterpret_cast<void*>(lrp + kColor), rgb, sizeof rgb);
            }
        }
    };
    Fog* s_fog;

    using FogUpdateFn = void(__fastcall*)(void* lrp, void* a2, float a3);
    FogUpdateFn oFogUpdate;
    void __fastcall hkFogUpdate(void* lrp, void* a2, float a3)
    {
        oFogUpdate(lrp, a2, a3);
        if (s_fog && s_fog->enabled && lrp) s_fog->Apply(reinterpret_cast<uintptr_t>(lrp));
        const int mode = FogControl::noFog;
        const uintptr_t at = reinterpret_cast<uintptr_t>(lrp);
        float rd = 0.f, end = 0.f;
        if (!mode || !lrp || !Game::Read(at + kRenderDistance, rd) || !Game::Read(at + kEnd, end) || rd < 16.f || end < rd * 0.4f) return;
        Game::Write(at + kStart, mode == 1 ? rd * 10.f : std::max(rd * 0.85f, 8.f));
        Game::Write(at + kEnd, mode == 1 ? rd * 11.f : std::max(rd, end));
    }
}

Module* CreateFog()
{
    s_fog = new Fog();
    s_fog->available = Hook(reinterpret_cast<void*>(Game::Base() + Off::kSetupFogFirst), &hkFogUpdate, reinterpret_cast<void**>(&oFogUpdate), "LevelRendererPlayer::setupFog");
    return s_fog;
}
