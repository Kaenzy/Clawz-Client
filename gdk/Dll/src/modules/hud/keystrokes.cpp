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
            settings.push_back(Setting::MakeToggle("Show sneak and sprint", false).Desc("Shift and Ctrl, below the space bar"));
            settings.push_back(Setting::MakeChoice("Letters", 0, {"W A S D", "Arrows"}).In("LOOK"));
            settings.push_back(Setting::MakeChoice("Space bar", 0, {"Word", "Line"}).In("LOOK"));
            settings.push_back(Setting::MakeColor("Key color", Theme::kHudBg, true).In("LOOK"));
            settings.push_back(Setting::MakeColor("Text color", Theme::kText).In("LOOK"));
            settings.push_back(Setting::MakeColor("Pressed text color", IM_COL32(255, 255, 255, 255)).In("LOOK"));
            settings.push_back(Setting::MakeToggle("Border", true).In("LOOK"));
            settings.push_back(Setting::MakeColor("Border color", Theme::kHudBorder, true).In("LOOK").Under(kBorder));
            settings.push_back(Setting::MakeToggle("Text shadow", false).In("LOOK"));
            settings.push_back(Setting::MakeSlider("Fade speed", 14.f, 3.f, 40.f, "%.0f").In("FEEL", "Fade speed"));
            settings.push_back(Setting::MakeSlider("Text size", 100.f, 60.f, 150.f, "%.0f%%").In("FEEL", "Text size"));
        }
        enum
        {
            kStyle, kPressMode, kColor, kBackground, kShrink, kRadius, kSize, kGap, kMouse, kSpace, kCps, kMods, kLetters, kSpaceStyle, kKeyColor,
            kTextColor, kPressedText, kBorder, kBorderColor, kShadow, kFade, kTextSize, kKeys = 9
        };

        void OnEnable() override { Input::WantMouse(this, true); }
        void OnDisable() override { Input::WantMouse(this, false); }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool) override
        {
            const bool down[kKeys] = {State::keyDown['W'], State::keyDown['A'], State::keyDown['S'], State::keyDown['D'],
                                  State::mouseDown[0], State::mouseDown[1], State::keyDown[VK_SPACE],
                                  State::keyDown[VK_SHIFT] || State::keyDown[VK_LSHIFT], State::keyDown[VK_CONTROL] || State::keyDown[VK_LCONTROL]};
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
            const bool down[kKeys] = {in(0.f, 1.3f), in(0.4f, 0.9f), in(2.f, 2.4f), in(1.5f, 1.9f),
                                  clicking && std::fmod(t, 0.125f) < 0.05f, rclick && std::fmod(t, 0.2f) < 0.08f, in(2.6f, 2.8f),
                                  in(1.5f, 2.4f), in(0.2f, 1.3f)};
            const ImVec2 size = Size();
            const ImVec2 pos{std::round((a.x + b.x - size.x) * 0.5f), std::round((a.y + b.y - size.y) * 0.5f)};
            const int start = dl->VtxBuffer.Size;
            dl->PushClipRect({a.x - 4000.f, a.y - 4000.f}, {b.x + 4000.f, b.y + 4000.f});
            Draw(dl, pos, down, clicking ? 8 : 0, rclick ? 5 : 0, m_previewAnim);
            dl->PopClipRect();
            // Shrunk to fit the box with every row on.
            const float scale = std::min(1.f, (b.y - a.y - 20.f) / size.y);
            const ImVec2 c{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
            if (scale < 1.f)
                for (int i = start; i < dl->VtxBuffer.Size; ++i) dl->VtxBuffer[i].pos = {c.x + (dl->VtxBuffer[i].pos.x - c.x) * scale, c.y + (dl->VtxBuffer[i].pos.y - c.y) * scale};
        }

    private:
        float m_anim[kKeys] = {}, m_previewAnim[kKeys] = {}, m_time = 0.f;

        float KeySize() const { return std::round(settings[kSize].value); }
        float SpaceHeight() const { return std::round(KeySize() * 0.65f); }
        ImVec2 Size() const
        {
            const float k = KeySize(), gap = std::round(settings[kGap].value);
            float h = k * 2 + gap;
            if (settings[kMouse].on) h += gap + k;
            if (settings[kSpace].on) h += gap + SpaceHeight();
            if (settings[kMods].on) h += gap + SpaceHeight();
            return {k * 3 + gap * 2, h};
        }

        // down: W A S D LMB RMB Space.
        ImVec2 Draw(ImDrawList* dl, ImVec2 pos, const bool* down, int cpsL, int cpsR, float* anim) const
        {
            const float k = KeySize(), gap = std::round(settings[kGap].value), x0 = pos.x, total = k * 3 + gap * 2;
            const float radius = std::min(settings[kRadius].value, k * 0.5f), fs = k / 40.f, ts = fs * settings[kTextSize].value / 100.f;
            const ImU32 keyColor = settings[kKeyColor].color, idle = settings[kTextColor].color, pressed = settings[kPressedText].color;
            const bool border = settings[kBorder].on, shadow = settings[kShadow].on;
            auto word = [&](ImFont* f, float size, ImVec2 c, ImU32 col, const char* s) {
                if (shadow) DrawCentered(dl, f, size, c + ImVec2{1.f, 1.f}, IM_COL32(0, 0, 0, 170), s);
                DrawCentered(dl, f, size, c, col, s);
            };
            const int style = settings[kStyle].choice;
            const float bg = settings[kBackground].value;
            auto key = [&](int idx, float x, float yy, float w, float h, const char* label, const char* sub = nullptr) {
                anim[idx] = Approach(anim[idx], down[idx] ? 1.f : 0.f, settings[kFade].value);
                const float t = anim[idx];
                const ImU32 press = ModeColor(settings[kPressMode].choice, static_cast<float>(idx) / kKeys, settings[kColor].color,
                                              settings[kColor].color, 1.f);
                ImVec2 p = {x, yy}, q = {x + w, yy + h};
                if (settings[kShrink].on && t > 0.f) // pressed key sinks a little
                {
                    const float inset = std::min(w, h) * 0.05f * t;
                    p = {p.x + inset, p.y + inset}, q = {q.x - inset, q.y - inset};
                }
                ImU32 text = idle;
                switch (style)
                {
                case 1: // Outline: faint fill, border takes the pressed color
                    if (bg > 0.f) dl->AddRectFilled(p, q, WithAlpha(keyColor, 0.45f * bg), radius);
                    if (t > 0.f) dl->AddRectFilled(p, q, WithAlpha(press, 0.22f * t), radius);
                    dl->AddRect(p, q, Lerp(WithAlpha(idle, 0.35f), press, t), radius, 0, 1.5f);
                    text = Lerp(idle, Lerp(pressed, press, 0.6f), t);
                    break;
                case 2: // Minimal: no box, the label lights up with a bar under it
                    if (bg > 0.f) dl->AddRectFilled(p, q, WithAlpha(keyColor, 0.25f * bg), radius);
                    if (t > 0.f) dl->AddRectFilled(p, q, WithAlpha(press, 0.12f * t), radius);
                    text = Lerp(WithAlpha(idle, 0.55f), Lerp(pressed, press, 0.5f), t);
                    if (t > 0.01f)
                    {
                        const float bw = std::min(w - 8.f, 16.f * fs + 12.f * fs * t) * t, cx = (p.x + q.x) * 0.5f, by = q.y - 5.f * fs;
                        dl->AddRectFilled({cx - bw * 0.5f, by - 2.f * fs}, {cx + bw * 0.5f, by}, press, 2.f * fs);
                    }
                    break;
                default: // Filled
                    if (bg > 0.f) dl->AddRectFilled(p, q, WithAlpha(keyColor, bg), radius);
                    if (t > 0.f) dl->AddRectFilled(p, q, WithAlpha(press, 0.85f * t), radius);
                    if (border) dl->AddRect(p, q, WithAlpha(settings[kBorderColor].color, std::max(bg, 0.4f)), radius);
                    text = Lerp(idle, pressed, t);
                    break;
                }
                const float cx = x + w * 0.5f, cy = yy + h * 0.5f;
                const int arrow = settings[kLetters].choice == 1 && idx < 4 ? idx : -1;
                if (arrow >= 0) // W up, A left, S down, D right
                {
                    const float r = 6.f * ts;
                    static const float kAngle[4] = {-kPi * 0.5f, kPi, kPi * 0.5f, 0.f};
                    ImVec2 v[3];
                    for (int i = 0; i < 3; ++i)
                    {
                        const float an = kAngle[arrow] + i * 2.f * kPi / 3.f;
                        v[i] = {cx + std::cos(an) * r, cy + std::sin(an) * r};
                    }
                    if (shadow) dl->AddTriangleFilled(v[0] + ImVec2{1, 1}, v[1] + ImVec2{1, 1}, v[2] + ImVec2{1, 1}, IM_COL32(0, 0, 0, 170));
                    dl->AddTriangleFilled(v[0], v[1], v[2], text);
                }
                else if (idx == 6 && settings[kSpaceStyle].choice == 1)
                    dl->AddRectFilled({cx - w * 0.2f, cy - 1.5f * fs}, {cx + w * 0.2f, cy + 1.5f * fs}, text, 1.5f * fs);
                else if (!sub)
                    word(Theme::Semi(), (idx >= 7 ? 12.f : 15.f) * ts, {cx, cy}, text, label);
                else
                {
                    // Label and CPS line share the key: centred as a pair.
                    word(Theme::Semi(), 14.f * ts, {cx, cy - 6.f * ts}, text, label);
                    word(Theme::Regular(), 11.f * ts, {cx, cy + 8.f * ts}, WithAlpha(text, style == 0 && t > 0.5f ? 0.86f : 0.6f), sub);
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
            if (settings[kMods].on)
            {
                const float w = (total - gap) * 0.5f;
                key(7, x0, yy, w, SpaceHeight(), "SHIFT");
                key(8, x0 + w + gap, yy, w, SpaceHeight(), "CTRL");
                yy += SpaceHeight() + gap;
            }
            return {total, yy - gap - pos.y};
        }
    };
}

Module* CreateKeystrokes() { return new Keystrokes(); }
