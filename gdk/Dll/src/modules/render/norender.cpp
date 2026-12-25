// No Render: "No weather" = clear sky client-side (Weather::forceClear: the Dimension::tick hook zeroes the
// rain / thunder levels, so no rain, splashes or dark sky). Clouds, particles and the sky are game options, held
// while the module (and the setting) is on; the player's own values come back when it is turned off. The DEBUG_DISABLE_RENDER_*
// options exist in the retail build too (ids from the OptionID name table, facts\optionids.txt).
#include "common.h"
#include "fog.h"
#include "options.h"
#include "weather.h"
#include "sigs.h"

namespace
{
    using namespace ModuleUtil;

    constexpr int kRenderClouds = 0x18A, kNoParticles = 0x117, kNoSky = 0x118;

    std::atomic<bool> s_noSunMoon = false, s_noStars = false;

    using SkyInsertFn = void(__fastcall*)(void* self, void* description);
    SkyInsertFn oSkyInsert;
    void __fastcall hkSkyInsert(void* self, void* description)
    {
        uint8_t kind = 0;
        if (Game::Read(reinterpret_cast<uintptr_t>(description) + 8, kind) && ((kind == 7 && s_noSunMoon) || (kind == 6 && s_noStars))) return;
        oSkyInsert(self, description);
    }

    // The fire over the screen while you burn: the game draws the fire block around the camera, moved down by 0.5.
    uint8_t* s_fireJump;  // 0F 84 rel32: not on fire -> skip it
    uint8_t* s_fireDrop;  // the instruction that loads the distance, [rip+disp]
    int32_t s_fireDropDisp;
    float* s_drop;        // our own distance, near the game's code
    void SetFire(int mode, float height) // 0 vanilla, 1 low, 2 none
    {
        static int applied = 0;
        if (s_drop)
        {
            const float distance = 0.5f + (1.f - height) * 0.5f;
            for (int i = 0; i < 4; ++i) s_drop[i] = Off::kFireDropPacked ? -distance : distance;
        }
        if (mode == applied || !s_fireJump || !s_fireDrop || !s_drop) return;
        if ((mode == 2) != (applied == 2)) Modules::WriteBytes(s_fireJump, mode == 2 ? std::vector<uint8_t>{0x90, 0xE9} : std::vector<uint8_t>{0x0F, 0x84});
        if ((mode == 1) != (applied == 1))
        {
            const int32_t disp = mode == 1 ? static_cast<int32_t>(reinterpret_cast<uint8_t*>(s_drop) - (s_fireDrop + Off::kFireDropLength)) : s_fireDropDisp;
            std::vector<uint8_t> bytes(4);
            memcpy(bytes.data(), &disp, 4);
            Modules::WriteBytes(s_fireDrop + Off::kFireDropDisp, bytes);
        }
        applied = mode;
    }

    class NoRender : public Module
    {
    public:
        NoRender() : Module("No Render", "Hide weather, fire, fog, clouds, particles or the sky", Category::Render)
        {
            settings.push_back(Setting::MakeToggle("No weather", true).Desc("Always a clear sky, only for you"));
            settings.push_back(Setting::MakeToggle("No clouds", false));
            settings.push_back(Setting::MakeToggle("No particles", false));
            settings.push_back(Setting::MakeToggle("No sky", false).Desc("No sun, moon or stars: a plain blue background"));
            settings.push_back(Setting::MakeToggle("No sun and moon", false));
            settings.push_back(Setting::MakeToggle("No stars", false));
            settings.push_back(Setting::MakeChoice("Fire overlay", 1, {"Vanilla", "Low fire", "No fire"}).Desc("The flames over your screen while you burn"));
            settings.push_back(Setting::MakeSlider("Low fire height", 50.f, 0.f, 100.f, "%.0f%%").Under(6, 1));
            settings.push_back(Setting::MakeToggle("No fog", false).Desc("Water and lava keep theirs"));
            settings.push_back(Setting::MakeChoice("Fog mode", 0, {"Remove", "Reduce"}).Under(8).Descs({"No fog at all", "Only a little, at the edge of the view"}));
        }

        void OnFrame() override
        {
            Weather::forceClear = settings[0].on;
            for (int i = 0; i < 3; ++i)
                if (settings[i + 1].on) m_held[i].Apply();
                else m_held[i].Restore();
            s_noSunMoon = settings[4].on, s_noStars = settings[5].on;
            SetFire(settings[6].choice, settings[7].value / 100.f);
            FogControl::noFog = settings[8].on ? settings[9].choice + 1 : 0;
        }
        void OnDisable() override
        {
            Weather::forceClear = false;
            s_noSunMoon = s_noStars = false;
            SetFire(0, 1.f);
            FogControl::noFog = 0;
            for (auto& h : m_held) h.Restore();
        }

    private:
        GameOptions::Held<bool> m_held[3] = {{kRenderClouds, false}, {kNoParticles, true}, {kNoSky, true}};
    };
}

Module* CreateNoRender()
{
    uint8_t* match = Sigs::Resolve(Sigs::SkyDescriptionInsert);
    if (match) Hook(match - 0x77, &hkSkyInsert, reinterpret_cast<void**>(&oSkyInsert), "BgfxFrameBuilder sky insert");
    if (uint8_t* fire = Sigs::Resolve(Sigs::FirstPersonFire)) s_fireJump = fire + 18;
    if ((s_fireDrop = Sigs::Resolve(Sigs::FirstPersonFireDrop)))
    {
        memcpy(&s_fireDropDisp, s_fireDrop + Off::kFireDropDisp, 4);
        s_drop = AllocNear(s_fireDrop);
    }
    Log("norender: fire %p, drop %p, block %p", s_fireJump, s_fireDrop, s_drop);
    return new NoRender();
}
