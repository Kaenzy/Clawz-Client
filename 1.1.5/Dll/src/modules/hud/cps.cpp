// CPS Counter: clicks per second (clicks recorded by the game input hook, clicks.cpp).
#include "common.h"
#include "clicks.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ CPS
    class CpsCounter : public PillHud
    {
    public:
        CpsCounter() : PillHud("CPS Counter", "Clicks per second for the left and right mouse button", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Show right button", true));
            AddStyle();
        }
        void OnEnable() override { Input::WantMouse(this, true); }
        void OnDisable() override { Input::WantMouse(this, false); }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool) override
        {
            char v[32];
            if (S(0).on) snprintf(v, sizeof v, "%d  |  %d", Input::Cps(0), Input::Cps(1));
            else snprintf(v, sizeof v, "%d", Input::Cps(0));
            return Pill(dl, pos, "CPS", v);
        }
    };
}

Module* CreateCpsCounter() { return new CpsCounter(); }
