// CPS Counter: clicks per second (clicks recorded by the game input hook, clicks.cpp).
#include "hudstyle.h"
#include "clicks.h"

namespace
{
    using namespace ModuleUtil;

    class CpsCounter : public StyledHud
    {
    public:
        enum { kRight, kLayout, kSeparator, kPeak, kHide };
        CpsCounter() : StyledHud("CPS Counter", "Clicks per second for the left and right mouse button", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Show right button", true));
            settings.push_back(Setting::MakeChoice("Buttons", 0, {"Together", "Labelled"}).Under(kRight).Descs({"CPS 8 | 3", "LMB 8  RMB 3"}));
            settings.push_back(Setting::MakeChoice("Separator", 0, {"|", "/", "-", ":"}).Under(kLayout, 0));
            settings.push_back(Setting::MakeToggle("Show highest", false).Desc("Your best left-click CPS since the counter was turned on"));
            settings.push_back(Setting::MakeToggle("Hide when not clicking", false));
            AddStyle();
        }
        void OnEnable() override
        {
            Input::WantMouse(this, true);
            m_peak = 0;
        }
        void OnDisable() override { Input::WantMouse(this, false); }
        void OnFrame() override
        {
            m_peak = std::max(m_peak, Input::Cps(0));
            if (Input::Cps(0) || Input::Cps(1)) m_lastClick = Seconds();
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            int left = Input::Cps(0), right = Input::Cps(1);
            if (preview && !left && !right) left = 8, right = 3;
            else if (S(kHide).on && !preview && Seconds() - m_lastClick > 1.0) return {0, 0};
            static const char* kSeparators[] = {"|", "/", "-", ":"};
            char l[32], r[16], p[16];
            snprintf(r, sizeof r, "%d", right);
            snprintf(p, sizeof p, "%d", std::max(m_peak, preview ? left : 0));
            HudPart parts[3];
            int n = 0;
            if (S(kRight).on && S(kLayout).choice == 1)
            {
                snprintf(l, sizeof l, "%d", left);
                parts[n++] = {"LMB", l};
                parts[n++] = {"RMB", r};
            }
            else
            {
                if (S(kRight).on) snprintf(l, sizeof l, "%d  %s  %d", left, kSeparators[std::clamp(S(kSeparator).choice, 0, 3)], right);
                else snprintf(l, sizeof l, "%d", left);
                parts[n++] = {"CPS", l};
            }
            if (S(kPeak).on) parts[n++] = {"MAX", p};
            return Parts(dl, pos, parts, n);
        }

    private:
        int m_peak = 0;
        double m_lastClick = -10.0;
    };
}

Module* CreateCpsCounter() { return new CpsCounter(); }
