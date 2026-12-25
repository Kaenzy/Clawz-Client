// Keystrokes: WASD, space and mouse buttons (+ CPS) as you press them; styles, shape and colors;
// the preview types on its own.
#include "common.h"
#include "clicks.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Keystrokes
    class Keystrokes : public Module
    {
    public:
        Keystrokes() : Module("Keystrokes", "Shows WASD, Space and mouse buttons as you press them", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeChoice("Style", 0, {"Filled", "Outline", "Minimal"}));
            settings.push_back(Setting::MakeChoice("Pressed color", 1, {"Rainbow", "Accent", "Custom"}));
            settings.push_back(Setting::MakeColor("Color", IM_COL32(120, 160, 255, 255)).Under(kPressMode, 2));
            settings.push_back(Setting::MakeSlider("Background", 1.f, 0.f, 1.f, "%.2f"));
            settings.push_back(Setting::MakeToggle("Shrink on press", true));
            settings.push_back(Setting::MakeSlider("Corner radius", 8.f, 0.f, 20.f, "%.0f").In("SHAPE", "Radius"));
            settings.push_back(Setting::MakeSlider("Key size", 40.f, 28.f, 60.f, "%.0f").In("SHAPE", "Size"));
            settings.push_back(Setting::MakeSlider("Gap", 4.f, 0.f, 12.f, "%.0f").In("SHAPE", "Gap"));
            settings.push_back(Setting::MakeToggle("Show mouse buttons", true));
            settings.push_back(Setting::MakeToggle("Show space bar", true));
            settings.push_back(Setting::MakeToggle("Show CPS on mouse buttons", true));
        }
        enum { kStyle, kPressMode, kColor, kBackground, kShrink, kRadius, kSize, kGap, kMouse, kSpace, kCps };

        void OnEnable() override { Input::WantMouse(this, true); }
        void OnDisable() override { Input::WantMouse(this, false); }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool) override
        {
            const bool down[7] = {State::keyDown['W'], State::keyDown['A'], State::keyDown['S'], State::keyDown['D'],
                                  State::mouseDown[0], State::mouseDown[1], State::keyDown[VK_SPACE]};
            return Draw(dl, pos, down, Input::Cps(0), Input::Cps(1), m_anim);
        }

        // ---- preview: a short loop of movement, jumps and clicks.
        bool HasPreview() const override { return true; }
        const char* PreviewHint(int) override { return "Live style"; }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int, const PreviewInput&) override
        {
            m_time = std::fmod(m_time + std::min(ImGui::GetIO().DeltaTime, 0.1f), 5.f);
            const float t = m_time;
            auto in = [&](float from, float to) { return t >= from && t < to; };
            const bool clicking = in(3.f, 3.9f), rclick = in(4.1f, 4.5f);
            const bool down[7] = {in(0.f, 1.3f), in(0.4f, 0.9f), in(2.f, 2.4f), in(1.5f, 1.9f),
                                  clicking && std::fmod(t, 0.125f) < 0.05f, rclick && std::fmod(t, 0.2f) < 0.08f, in(2.6f, 2.8f)};
            const ImVec2 size = Size();
            const ImVec2 pos{std::round((a.x + b.x - size.x) * 0.5f), std::round((a.y + b.y - size.y) * 0.5f)};
            Draw(dl, pos, down, clicking ? 8 : 0, rclick ? 5 : 0, m_previewAnim);
        }

    private:
        float m_anim[7] = {}, m_previewAnim[7] = {}, m_time = 0.f;

        float KeySize() const { return std::round(settings[kSize].value); }
        float SpaceHeight() const { return std::round(KeySize() * 0.65f); }
        ImVec2 Size() const
        {
            const float k = KeySize(), gap = std::round(settings[kGap].value);
            float h = k * 2 + gap;
            if (settings[kMouse].on) h += gap + k;
            if (settings[kSpace].on) h += gap + SpaceHeight();
            return {k * 3 + gap * 2, h};
        }

        // down: W A S D LMB RMB Space.
        ImVec2 Draw(ImDrawList* dl, ImVec2 pos, const bool* down, int cpsL, int cpsR, float* anim) const
        {
            const float k = KeySize(), gap = std::round(settings[kGap].value), x0 = pos.x, total = k * 3 + gap * 2;
            const float radius = std::min(settings[kRadius].value, k * 0.5f), fs = k / 40.f;
            const int style = settings[kStyle].choice;
            const float bg = settings[kBackground].value;
            auto key = [&](int idx, float x, float yy, float w, float h, const char* label, const char* sub = nullptr) {
                anim[idx] = Approach(anim[idx], down[idx] ? 1.f : 0.f, 14.f);
                const float t = anim[idx];
                const ImU32 press = ModeColor(settings[kPressMode].choice, static_cast<float>(idx) / 7.f, settings[kColor].color,
                                              settings[kColor].color, 1.f);
                ImVec2 p = {x, yy}, q = {x + w, yy + h};
                if (settings[kShrink].on && t > 0.f) // pressed key sinks a little
                {
                    const float inset = std::min(w, h) * 0.05f * t;
                    p = {p.x + inset, p.y + inset}, q = {q.x - inset, q.y - inset};
                }
                ImU32 text = Theme::kText;
                switch (style)
                {
                case 1: // Outline: faint fill, border takes the pressed color
                    if (bg > 0.f) dl->AddRectFilled(p, q, WithAlpha(Theme::kHudBg, 0.45f * bg), radius);
                    if (t > 0.f) dl->AddRectFilled(p, q, WithAlpha(press, 0.22f * t), radius);
                    dl->AddRect(p, q, Lerp(WithAlpha(Theme::kText, 0.35f), press, t), radius, 0, 1.5f);
                    text = Lerp(Theme::kText, press, t * 0.6f);
                    break;
                case 2: // Minimal: no box, the label lights up with a bar under it
                    if (bg > 0.f) dl->AddRectFilled(p, q, WithAlpha(Theme::kHudBg, 0.25f * bg), radius);
                    if (t > 0.f) dl->AddRectFilled(p, q, WithAlpha(press, 0.12f * t), radius);
                    text = Lerp(WithAlpha(Theme::kText, 0.55f), Lerp(Theme::kText, press, 0.5f), t);
                    if (t > 0.01f)
                    {
                        const float bw = std::min(w - 8.f, 16.f * fs + 12.f * fs * t) * t, cx = (p.x + q.x) * 0.5f, by = q.y - 5.f * fs;
                        dl->AddRectFilled({cx - bw * 0.5f, by - 2.f * fs}, {cx + bw * 0.5f, by}, press, 2.f * fs);
                    }
                    break;
                default: // Filled
                    if (bg > 0.f) dl->AddRectFilled(p, q, WithAlpha(Theme::kHudBg, bg), radius);
                    if (t > 0.f) dl->AddRectFilled(p, q, WithAlpha(press, 0.85f * t), radius);
                    dl->AddRect(p, q, WithAlpha(Theme::kHudBorder, std::max(bg, 0.4f)), radius);
                    text = Lerp(Theme::kText, IM_COL32(255, 255, 255, 255), t);
                    break;
                }
                const float cx = x + w * 0.5f, cy = yy + h * 0.5f;
                if (!sub)
                    DrawCentered(dl, Theme::Semi(), 15.f * fs, {cx, cy}, text, label);
                else
                {
                    // Label and CPS line share the key: centred as a pair.
                    DrawCentered(dl, Theme::Semi(), 14.f * fs, {cx, cy - 6.f * fs}, text, label);
                    DrawCentered(dl, Theme::Regular(), 11.f * fs, {cx, cy + 8.f * fs},
                                 style == 0 && t > 0.5f ? IM_COL32(255, 255, 255, 220) : WithAlpha(text, 0.6f), sub);
                }
            };

            float yy = pos.y;
            key(0, x0 + k + gap, yy, k, k, "W");
            yy += k + gap;
            key(1, x0, yy, k, k, "A");
            key(2, x0 + k + gap, yy, k, k, "S");
            key(3, x0 + (k + gap) * 2, yy, k, k, "D");
            yy += k + gap;
            if (settings[kMouse].on)
            {
                const float w = (total - gap) * 0.5f;
                char l[16] = "", r[16] = "";
                const bool cps = settings[kCps].on;
                if (cps)
                {
                    snprintf(l, sizeof l, "%d CPS", cpsL);
                    snprintf(r, sizeof r, "%d CPS", cpsR);
                }
                key(4, x0, yy, w, k, "LMB", cps ? l : nullptr);
                key(5, x0 + w + gap, yy, w, k, "RMB", cps ? r : nullptr);
                yy += k + gap;
            }
            if (settings[kSpace].on)
            {
                key(6, x0, yy, total, SpaceHeight(), "SPACE");
                yy += SpaceHeight() + gap;
            }
            return {total, yy - gap - pos.y};
        }
    };
}

Module* CreateKeystrokes() { return new Keystrokes(); }
