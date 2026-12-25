// Aspect Ratio (stretched resolution): the world camera's projection is built for another aspect ratio
// and fills the whole window, so the world looks stretched like a 4:3 game on a 16:9 screen, without
// black bars. Menus stay sharp and unstretched, the HUD too unless "Stretch HUD" is on (uitree.cpp). 1.26: the renderLevel hook in camera.cpp rescales
// the projection's x factor (LevelRendererPlayer +0xF58 = y factor / aspect) through Camera::aspect.
#include "common.h"
#include "camera.h"
#include "uitree.h"
#include "state.h"

namespace
{
    using namespace ModuleUtil;

    constexpr float kPresets[] = {4.f / 3.f, 5.f / 4.f, 16.f / 10.f, 3.f / 2.f};

    class AspectRatio : public Module, public Camera::AspectFilter
    {
    public:
        AspectRatio() : Module("Aspect Ratio", "Stretched resolution: play at 4:3 or any ratio, stretched to fill the screen", Category::Render)
        {
            settings.push_back(Setting::MakeChoice("Ratio", 0, {"4:3", "5:4", "16:10", "3:2", "Custom"}));
            settings.push_back(Setting::MakeSlider("Custom ratio", 1.33f, 1.f, 2.4f, "%.2f : 1").Under(0, 4));
            settings.push_back(Setting::MakeToggle("Stretch hand", true).Desc("Your hand and held item get wider too, without moving"));
            settings.push_back(Setting::MakeToggle("Stretch HUD", false).Desc("Hotbar, chat, scoreboard, crosshair and Clawz's own HUD, like a real stretched resolution"));
        }

        void OnFrame() override
        {
            UiTree::SetHudAspect(settings[3].on ? Target() : 0.f);
            State::hudStretch = settings[3].on ? UiTree::HudStretch() : 1.f;
        }
        void OnDisable() override
        {
            UiTree::SetHudAspect(0.f);
            State::hudStretch = 1.f;
        }

        float Target() const
        {
            const int c = settings[0].choice;
            return c >= 0 && c < 4 ? kPresets[c] : std::clamp(settings[1].value, 1.f, 2.4f);
        }

        // Render thread (world camera setup): ease the aspect toward the target, in log space so a change
        // looks uniform whichever way it goes. `screen` = the window's aspect the game asked for.
        float FilterAspect(float screen) override
        {
            const double now = Seconds();
            const float dt = m_last > 0.0 ? std::clamp(float(now - m_last), 0.f, 0.1f) : 0.f;
            m_last = now;
            const float goal = enabled ? std::log(Target() / screen) : 0.f;
            m_log += (goal - m_log) * (1.f - std::exp(-12.f * dt));
            if (std::fabs(goal - m_log) < 1e-4f) m_log = goal;
            Camera::handStretch = settings[2].on ? std::exp(-m_log) : 1.f;
            return screen * std::exp(m_log);
        }

        // Preview: a few blocks on a horizon in a window-shaped frame, stretched the way the world will be;
        // the dashed box marks how much of the normal view is still on screen.
        bool HasPreview() const override { return true; }
        bool PreviewBackground() const override { return false; } // draws its own scene
        const char* PreviewHint(int) override
        {
            static char text[32];
            const ImVec2 d = ImGui::GetIO().DisplaySize;
            const float k = d.y > 0 ? (d.x / d.y) / Target() : 1.f;
            snprintf(text, sizeof text, k >= 1.f ? "%.2fx wider" : "%.2fx narrower", k >= 1.f ? k : 1.f / k);
            return text;
        }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int, const PreviewInput&) override
        {
            const ImVec2 d = ImGui::GetIO().DisplaySize;
            const float screen = d.y > 0 ? d.x / d.y : 16.f / 9.f;
            // Animated toward the current setting (UI thread: its own easing, not the render one).
            m_previewK = Approach(m_previewK, screen / Target(), 4.f);
            const float k = m_previewK;

            // Window-shaped frame centered in the dock.
            const float pad = 6.f, w = std::min(b.x - a.x - 2 * pad, (b.y - a.y - 2 * pad) * screen), h = w / screen;
            const ImVec2 c{std::floor((a.x + b.x) * 0.5f), std::floor((a.y + b.y) * 0.5f) - 10.f};
            const ImVec2 p0{c.x - w * 0.5f, c.y - h * 0.5f}, p1{c.x + w * 0.5f, c.y + h * 0.5f};
            const float r = 6.f;
            dl->PushClipRect(p0, p1, true);
            const float horizon = p0.y + h * 0.58f;
            dl->AddRectFilledMultiColor(p0, {p1.x, horizon}, IM_COL32(104, 150, 230, 255), IM_COL32(104, 150, 230, 255),
                                        IM_COL32(170, 200, 245, 255), IM_COL32(170, 200, 245, 255));
            dl->AddRectFilled({p0.x, horizon}, p1, IM_COL32(86, 140, 60, 255));

            // Blocks: front face + top face, x offsets and widths scaled by k (the stretch).
            const float unit = h * 0.3f;
            auto block = [&](float x, float depth) {
                const float s = unit / depth, cx = c.x + x * unit * k / depth, base = horizon + h * 0.2f / depth;
                const float half = s * 0.5f * k, top = s * 0.28f;
                const ImVec2 f0{cx - half, base - s}, f1{cx + half, base};
                dl->AddRectFilled(f0, f1, IM_COL32(134, 96, 67, 255));
                dl->AddRectFilled(f0, {f1.x, f0.y + s * 0.22f}, IM_COL32(96, 160, 64, 255));
                ColorQuad(dl, {f0.x, f0.y}, {f1.x, f0.y}, {f1.x - half * 0.3f, f0.y - top}, {f0.x + half * 0.3f, f0.y - top},
                          IM_COL32(112, 180, 76, 255), IM_COL32(112, 180, 76, 255), IM_COL32(126, 196, 88, 255), IM_COL32(126, 196, 88, 255));
            };
            block(-2.2f, 1.5f);
            block(2.0f, 1.3f);
            block(0.f, 1.f);

            // The part of the normal view that stays visible (narrower when stretched wider).
            if (k > 1.001f)
            {
                const float vw = w / k;
                const ImVec2 v0{c.x - vw * 0.5f, p0.y + 1}, v1{c.x + vw * 0.5f, p1.y - 1};
                for (float y = v0.y; y < v1.y; y += 8.f)
                {
                    dl->AddLine({v0.x, y}, {v0.x, std::min(y + 4.f, v1.y)}, IM_COL32(255, 255, 255, 150), 1.f);
                    dl->AddLine({v1.x, y}, {v1.x, std::min(y + 4.f, v1.y)}, IM_COL32(255, 255, 255, 150), 1.f);
                }
            }
            dl->PopClipRect();
            dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 40), r, 0, 1.f);
            if (k > 1.001f)
                DrawCentered(dl, Theme::Regular(), 12.f, {c.x, p1.y + 16.f}, Theme::kTextDim, "Dashed lines: edges of the normal view");
        }

    private:
        float m_log = 0.f; // log(current aspect / window aspect), eased
        double m_last = 0.0;
        float m_previewK = 1.f;
    };

}

Module* CreateAspectRatio()
{
    auto* m = new AspectRatio();
    m->available = Camera::FovHooked();
    Camera::aspect = m;
    return m;
}
