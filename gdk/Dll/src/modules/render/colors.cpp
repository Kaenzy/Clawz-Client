// Saturation: stronger or weaker colors for the world or the whole picture (drawn in blur.cpp, called by dllmain.cpp).
#include "common.h"
#include "blur.h"

namespace
{
    class SaturationModule : public Module
    {
    public:
        SaturationModule() : Module("Saturation", "Stronger or softer game colors", Category::Render)
        {
            settings.push_back(Setting::MakeSlider("Amount", 140.f, 0.f, 200.f, "%.0f%%").Desc("100% = normal, 0% = black and white"));
            settings.push_back(Setting::MakeChoice("Apply to", 0, {"World only", "Whole screen"})
                                   .Descs({"Terrain, sky and mobs. The hotbar keeps its colors, open menus don't", "Everything the game shows, also the hotbar and menus"}));
        }
        void OnFrame() override
        {
            MotionBlur::saturation = settings[0].value / 100.f;
            MotionBlur::saturateWorldOnly = settings[1].choice == 0;
        }
        void OnDisable() override { MotionBlur::saturation = 1.f; }
    };
}

Module* CreateSaturation() { return new SaturationModule(); }
