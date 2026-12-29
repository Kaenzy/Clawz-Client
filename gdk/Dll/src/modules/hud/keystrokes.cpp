// Keystrokes: the movement keys set in Minecraft (or chosen here), space and mouse buttons (+ CPS) as you press them; styles, shape and colors;
// the preview types on its own.
#include "common.h"
#include "clicks.h"
#include "form.h"
#include "gamekeys.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Keystrokes
    class Keystrokes : public Module
    {
    public:
        Keystrokes() : Module("Keystrokes", "Shows your movement keys and mouse buttons as you press them", Category::Hud)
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
            settings.push_back(Setting::MakeToggle("Show sneak and sprint", false).Desc("Below the space bar"));
            settings.push_back(Setting::MakeChoice("Keys", 0, {"Minecraft's", "My own"}).In("KEYS").Descs({"Follows your keys in Minecraft's settings", "Choose the keys to show"}));
            const std::pair<const char*, int> keys[] = {{"Forward", 'W'}, {"Left", 'A'}, {"Back", 'S'}, {"Right", 'D'}, {"Jump", VK_SPACE}, {"Sneak", VK_LSHIFT}, {"Sprint", VK_LCONTROL}};
            for (const auto& [name, vk] : keys) settings.push_back(Setting::MakeKey(name, vk).In("KEYS").Under(kOwnKeys, 1).Shown());
            settings.push_back(Setting::MakeChoice("Letters", 0, {"Keys", "Arrows"}).In("LOOK"));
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
            kStyle, kPressMode, kColor, kBackground, kShrink, kRadius, kSize, kGap, kMouse, kSpace, kCps, kMods, kOwnKeys, kFirstKey, kLetters = kFirstKey + GameKeys::kCount, kSpaceStyle, kKeyColor,
            kTextColor, kPressedText, kBorder, kBorderColor, kShadow, kFade, kTextSize, kKeys = 9
        };

        void OnEnable() override { Input::WantMouse(this, true); }
        void OnDisable() override { Input::WantMouse(this, false); }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool) override
        {
            using namespace GameKeys;
            bool down[kKeys] = {Down(kForward), Down(kLeft), Down(kBack), Down(kRight), State::mouseDown[0], State::mouseDown[1], Down(kJump), Down(kSneak), Down(kSprint)};
            if (!InWorldInput()) std::fill(std::begin(down), std::end(down), false); // typing in the chat moves nobody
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

        GameKeys::Keys KeysOf(GameKeys::Action a) const
        {
            if (settings[kOwnKeys].choice == 1) return {{settings[kFirstKey + a].key}};
            return GameKeys::Get(a);
        }
        bool Down(GameKeys::Action a) const
        {
            const auto held = [](int vk) -> bool {
                switch (vk) // Minecraft doesn't tell left and right apart
                {
                case 0: return false;
                case VK_LBUTTON: return State::mouseDown[0];
                case VK_RBUTTON: return State::mouseDown[1];
                case VK_SHIFT: return State::keyDown[VK_SHIFT] || State::keyDown[VK_LSHIFT] || State::keyDown[VK_RSHIFT];
                case VK_CONTROL: return State::keyDown[VK_CONTROL] || State::keyDown[VK_LCONTROL] || State::keyDown[VK_RCONTROL];
                case VK_MENU: return State::keyDown[VK_MENU] || State::keyDown[VK_LMENU] || State::keyDown[VK_RMENU];
                }
                return vk > 0 && vk < 256 && State::keyDown[vk];
            };
            for (const int vk : KeysOf(a).vk)
                if (held(vk)) return true;
            return false;
        }
        // Short enough for a key: "W", "SHIFT", "M4".
        static std::string Label(int vk)
        {
            switch (vk)
            {
            case 0: return "-";
            case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return "SHIFT";
            case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return "CTRL";
            case VK_MENU: case VK_LMENU: case VK_RMENU: return "ALT";
            case VK_SPACE: return "SPACE";
            case VK_CAPITAL: return "CAPS";
            case VK_LBUTTON: return "LMB";
            case VK_RBUTTON: return "RMB";
            case VK_MBUTTON: return "MMB";
            case VK_XBUTTON1: return "M4";
            case VK_XBUTTON2: return "M5";
            }
            std::string s = Theme::KeyText(vk);
            for (char& c : s)
                if (c >= 'a' && c <= 'z') c -= 32;
            return s;
        }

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

        // down: forward, left, back, right, LMB, RMB, jump, sneak, sprint.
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
            int vks[kKeys] = {};
            std::string names[kKeys];
            for (const auto [idx, action] : {std::pair{0, GameKeys::kForward}, {1, GameKeys::kLeft}, {2, GameKeys::kBack}, {3, GameKeys::kRight}, {6, GameKeys::kJump}, {7, GameKeys::kSneak}, {8, GameKeys::kSprint}})
                vks[idx] = KeysOf(action).vk[0], names[idx] = Label(vks[idx]);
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
                    dl->AddRectFilled(p, q, Over(WithAlpha(keyColor, 0.45f * bg), WithAlpha(press, 0.22f * t)), radius);
                    dl->AddRect(p, q, Lerp(WithAlpha(idle, 0.35f), press, t), radius, 0, 1.5f);
                    text = Lerp(idle, Lerp(pressed, press, 0.6f), t);
                    break;
                case 2: // Minimal: no box, the label lights up with a bar under it
                    dl->AddRectFilled(p, q, Over(WithAlpha(keyColor, 0.25f * bg), WithAlpha(press, 0.12f * t)), radius);
                    text = Lerp(WithAlpha(idle, 0.55f), Lerp(pressed, press, 0.5f), t);
                    if (t > 0.01f)
                    {
                        const float bw = std::min(w - 8.f, 16.f * fs + 12.f * fs * t) * t, cx = (p.x + q.x) * 0.5f, by = q.y - 5.f * fs;
                        dl->AddRectFilled({cx - bw * 0.5f, by - 2.f * fs}, {cx + bw * 0.5f, by}, press, 2.f * fs);
                    }
                    break;
                default: // Filled
                    dl->AddRectFilled(p, q, Over(WithAlpha(keyColor, bg), WithAlpha(press, 0.85f * t)), radius);
                    if (border) dl->AddRect(p, q, WithAlpha(settings[kBorderColor].color, std::max(bg, 0.4f)), radius);
                    text = Lerp(idle, pressed, t);
                    break;
                }
                const float cx = x + w * 0.5f, cy = yy + h * 0.5f;
                const int arrow = vks[idx] == VK_UP ? 0 : vks[idx] == VK_LEFT ? 1 : vks[idx] == VK_DOWN ? 2 : vks[idx] == VK_RIGHT ? 3 : settings[kLetters].choice == 1 && idx < 4 ? idx : -1;
                if (arrow >= 0) // up, left, down, right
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
                else if (vks[idx] == VK_SPACE && settings[kSpaceStyle].choice == 1)
                    dl->AddRectFilled({cx - w * 0.2f, cy - 1.5f * fs}, {cx + w * 0.2f, cy + 1.5f * fs}, text, 1.5f * fs);
                else if (!sub)
                {
                    float size = (idx >= 7 ? 12.f : 15.f) * ts;
                    const float width = Theme::Semi()->CalcTextSizeA(size, FLT_MAX, 0.f, label).x, room = w - 8.f * fs;
                    if (width > room) size *= room / width; // a long name on a small key
                    word(Theme::Semi(), size, {cx, cy}, text, label);
                }
                else
                {
                    // Label and CPS line share the key: centred as a pair.
                    word(Theme::Semi(), 14.f * ts, {cx, cy - 6.f * ts}, text, label);
                    word(Theme::Regular(), 11.f * ts, {cx, cy + 8.f * ts}, WithAlpha(text, style == 0 && t > 0.5f ? 0.86f : 0.6f), sub);
                }
            };

            float yy = pos.y;
            key(0, x0 + k + gap, yy, k, k, names[0].c_str());
            yy += k + gap;
            key(1, x0, yy, k, k, names[1].c_str());
            key(2, x0 + k + gap, yy, k, k, names[2].c_str());
            key(3, x0 + (k + gap) * 2, yy, k, k, names[3].c_str());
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
                key(6, x0, yy, total, SpaceHeight(), names[6].c_str());
                yy += SpaceHeight() + gap;
            }
            if (settings[kMods].on)
            {
                const float w = (total - gap) * 0.5f;
                key(7, x0, yy, w, SpaceHeight(), names[7].c_str());
                key(8, x0 + w + gap, yy, w, SpaceHeight(), names[8].c_str());
                yy += SpaceHeight() + gap;
            }
            return {total, yy - gap - pos.y};
        }
    };
}

Module* CreateKeystrokes() { return new Keystrokes(); }
