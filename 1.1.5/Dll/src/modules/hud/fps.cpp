// FPS Counter: State::fps (half-second windows, measured in the Present hook).
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ FPS
    class FpsCounter : public PillHud
    {
    public:
        enum { kLabelText, kColorBy };
        FpsCounter() : PillHud("FPS Counter", "Frames per second", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeChoice("Label text", 0, {"FPS", "fps", "Frames"}));
            settings.push_back(Setting::MakeToggle("Color by FPS", false).Desc("Green at 60+, yellow at 30+, red below"));
            AddStyle();
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool) override
        {
            const int fps = static_cast<int>(State::fps + 0.5f);
            char v[16];
            snprintf(v, sizeof v, "%d", fps);
            static const char* labels[] = {"FPS", "fps", "Frames"};
            const ImU32 color = S(kColorBy).on ? RatingColor(fps >= 60 ? 0 : fps >= 30 ? 1 : 2) : 0;
            return Pill(dl, pos, labels[std::clamp(S(kLabelText).choice, 0, 2)], v, color);
        }
    };
}

Module* CreateFpsCounter() { return new FpsCounter(); }
