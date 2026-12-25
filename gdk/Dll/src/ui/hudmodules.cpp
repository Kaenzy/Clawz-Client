// Watermark and Module List: HUD modules that use the menu's gradient helpers.
#include "ui.h"
#include "hudstyle.h"

namespace ServerStatus { int Ping(); } // modules/hud/ping.cpp

namespace Ui
{
    // ---------------------------------------------------------------- HUD: watermark + module list
    // Both are regular HUD modules (movable in the HUD editor) but live here because they use the
    // menu's gradient helpers. They are on by default and not shown in the module list themselves.
    using ModuleUtil::StyledHud;
    using ModuleUtil::Rainbow;
    using ModuleUtil::Now;

    class WatermarkModule : public StyledHud
    {
    public:
        enum { kFps, kTime, kClock, kPing, kVersion, kLogo, kName, kNameColor, kInfoColor, kSize };
        WatermarkModule() : StyledHud("Watermark", "Client name with version, FPS and time", Category::Hud)
        {
            hud = true;
            listed = false;
            enabled = true;
            switchAnim = 1.f;
            settings.push_back(Setting::MakeToggle("Show FPS", true));
            settings.push_back(Setting::MakeToggle("Show time", true));
            settings.push_back(Setting::MakeChoice("Clock", 0, {"24 h", "12 h"}).Under(kTime));
            settings.push_back(Setting::MakeToggle("Show ping", false).Desc("Only while you're on a server"));
            settings.push_back(Setting::MakeToggle("Show version", true));
            settings.push_back(Setting::MakeToggle("Show logo", true));
            settings.push_back(Setting::MakeToggle("Show name", true));
            settings.push_back(Setting::MakeChoice("Name color", 0, {"Accent", "Rainbow", "White"}).Under(kName));
            settings.push_back(Setting::MakeColor("Info color", IM_COL32(178, 178, 196, 255)));
            settings.push_back(Setting::MakeSlider("Height", 38.f, 24.f, 56.f, "%.0f").In("SHAPE", "Height"));
            card.Add(this, -1, {IM_COL32(13, 13, 19, 235), 10.f, true});
        }
        bool DefaultPosition(ImVec2, ImVec2& pos) override
        {
            pos = {14.f, 14.f};
            return true;
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool) override
        {
            std::string info;
            auto add = [&](const char* text) { info += (info.empty() ? "" : "  \xC2\xB7  "), info += text; };
            char t[32];
            if (S(kVersion).on) add(CLIENT_VERSION);
            if (S(kFps).on) snprintf(t, sizeof t, "%d fps", int(State::fps + 0.5f)), add(t);
            if (S(kPing).on)
                if (const int ms = ServerStatus::Ping(); ms >= 0) snprintf(t, sizeof t, "%d ms", ms), add(t);
            if (S(kTime).on)
            {
                SYSTEMTIME st;
                GetLocalTime(&st);
                if (S(kClock).choice == 0) snprintf(t, sizeof t, "%02d:%02d", st.wHour, st.wMinute);
                else snprintf(t, sizeof t, "%d:%02d %s", st.wHour % 12 ? st.wHour % 12 : 12, st.wMinute, st.wHour < 12 ? "AM" : "PM");
                add(t);
            }
            const bool logo = S(kLogo).on, name = S(kName).on;
            if (!logo && !name && info.empty()) return {0, 0};
            // [logo badge] Clawz  |  1.26.51 · 144 fps · 13:25
            const float h = std::round(S(kSize).value), k = h / 38.f, nameSize = std::round(21.f * k), infoSize = std::round(15.f * k);
            const float edge = std::round(14.f * k), badge = std::round(24.f * k), inset = std::round((h - badge) * 0.5f);
            const ImVec2 ns = name ? TextSize(s_fontTitle, nameSize, CLIENT_NAME) : ImVec2{};
            const ImVec2 is = info.empty() ? ImVec2{} : TextSize(s_fontSemi, infoSize, info.c_str());
            float w = logo ? inset + 1.f + badge : edge;
            const float nameX = w + (logo ? std::round(10.f * k) : 0.f);
            if (name) w = nameX + ns.x;
            const float lineX = w + edge;
            if (!info.empty()) w = (name ? lineX + edge + 1.f : nameX) + is.x;
            const float infoX = w - is.x;
            w += name || !info.empty() ? edge : inset + 1.f;
            const ImVec2 p = pos, q = {p.x + w, p.y + h};
            card.Draw(dl, p, q);
            if (logo)
            {
                const ImVec2 b = {p.x + inset + 1.f, p.y + inset}, be = {b.x + badge, b.y + badge};
                Gradient(dl, b, be, A1(), A2(), [&] { dl->AddRectFilled(b, be, IM_COL32_WHITE, 7.f * k); });
                CatHead(dl, {b.x + badge * 0.5f, b.y + badge * 0.52f}, 17.5f * k, IM_COL32_WHITE, IM_COL32(44, 26, 66, 255));
            }
            if (name)
            {
                const int mode = S(kNameColor).choice;
                const ImU32 c0 = mode == 0 ? A1() : mode == 1 ? Rainbow(Now() * 0.2f) : kText, c1 = mode == 0 ? A2() : mode == 1 ? Rainbow(Now() * 0.2f + 0.3f) : kText;
                GradientText(dl, s_fontTitle, nameSize, {p.x + nameX, std::round(p.y + (h - ns.y) * 0.5f)}, CLIENT_NAME, c0, c1, 1.f);
                if (!info.empty()) dl->AddRectFilled({p.x + lineX, p.y + h * 0.29f}, {p.x + lineX + 1.f, q.y - h * 0.29f}, IM_COL32(255, 255, 255, 28));
            }
            if (!info.empty()) dl->AddText(s_fontSemi, infoSize, {std::round(p.x + infoX), std::round(p.y + (h - is.y) * 0.5f)}, S(kInfoColor).color, info.c_str());
            return {w, h};
        }
    };
    WatermarkModule* s_watermark;

    class ModuleListModule : public StyledHud
    {
    public:
        enum { kTextColor, kCustom, kBackground, kBgColor, kBar, kSide, kTextSize, kRow, kSort, kCase, kFont, kShadow };
        ModuleListModule() : StyledHud("Module List", "Enabled modules listed on screen", Category::Hud)
        {
            hud = true;
            listed = false;
            enabled = true;
            switchAnim = 1.f;
            settings.push_back(Setting::MakeChoice("Text color", 0, {"Wave", "Accent", "White", "Rainbow", "Custom"}));
            settings.push_back(Setting::MakeColor("Custom color", IM_COL32(255, 170, 200, 255)).Under(kTextColor, 4).Label("Color"));
            settings.push_back(Setting::MakeToggle("Background", true));
            settings.push_back(Setting::MakeColor("Background color", IM_COL32(10, 10, 16, 185), true).Under(kBackground));
            settings.push_back(Setting::MakeToggle("Accent bar", true));
            settings.push_back(Setting::MakeChoice("Bar side", 0, {"Screen edge", "Inside"}).Under(kBar));
            settings.push_back(Setting::MakeSlider("Text size", 18.f, 11.f, 30.f, "%.0f px").In("SIZE", "Text"));
            settings.push_back(Setting::MakeSlider("Row spacing", 9.f, 0.f, 20.f, "%.0f px").In("SIZE", "Rows"));
            settings.push_back(Setting::MakeChoice("Order", 0, {"Longest first", "A to Z", "By tab"}).In("LIST"));
            settings.push_back(Setting::MakeChoice("Letters", 0, {"Normal", "lower", "UPPER"}).In("LIST"));
            settings.push_back(Setting::MakeChoice("Font", 0, {"Semibold", "Regular", "Mono"}).In("LIST"));
            settings.push_back(Setting::MakeToggle("Text shadow", false).In("LIST"));
        }
        bool DefaultPosition(ImVec2 display, ImVec2& pos) override
        {
            pos = {display.x - 12.f - hudSize.x, 12.f}; // top-right; size from last frame
            return true;
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const float fs = std::round(S(kTextSize).value);
            ImFont* font = S(kFont).choice == 1 ? s_fontRegular : S(kFont).choice == 2 ? s_fontMono : s_fontSemi;
            struct Row { std::string name; float anim; ImVec2 size; };
            static std::vector<Row> rows; // reused every frame
            rows.clear();
            auto add = [&](const char* name, float anim) {
                std::string n = name;
                if (const int letters = S(kCase).choice)
                    for (char& c : n) c = static_cast<char>(letters == 1 ? tolower(static_cast<unsigned char>(c)) : toupper(static_cast<unsigned char>(c)));
                const ImVec2 size = TextSize(font, fs, n.c_str());
                rows.push_back({std::move(n), anim, size});
            };
            for (Module* m : Modules::All())
                if (m->listed && m->switchAnim > 0.f) add(m->name, m->switchAnim);
            if (rows.empty() && preview)
                for (const char* n : {"Fullbright", "Keystrokes", "Zoom"}) add(n, 1.f);
            const int order = S(kSort).choice; // "By tab" is the order they already have
            if (order == 0) std::stable_sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.size.x > y.size.x; });
            else if (order == 1) std::stable_sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.name < y.name; });

            // Rows hug the side of the screen the list sits on.
            const bool right = hudX < 0.f || hudRight;
            const float side = std::round(fs * 0.61f), space = std::round(S(kRow).value);
            float width = 0.f;
            for (const Row& r : rows) width = std::max(width, r.size.x + side * 2.f);
            float y = pos.y;
            int i = 0;
            for (const Row& r : rows)
            {
                const float t = EaseOutCubic(r.anim);
                const float w = r.size.x + side * 2.f, h = r.size.y + space;
                const float x = right ? pos.x + width - w * t : pos.x - w * (1.f - t);
                const int mode = S(kTextColor).choice;
                const ImU32 col = mode == 0 ? AccentWave(-i * 0.55f) : mode == 1 ? A1() : mode == 2 ? kText : mode == 3 ? Rainbow(Now() * 0.2f - i * 0.05f) : S(kCustom).color;
                if (S(kBackground).on) dl->AddRectFilled({x, y}, {x + w, y + h}, WithAlpha(S(kBgColor).color, t));
                if (S(kBar).on)
                {
                    const float bx = right == (S(kSide).choice == 0) ? x + w - 2.5f : x;
                    dl->AddRectFilled({bx, y}, {bx + 2.5f, y + h}, WithAlpha(col, t));
                }
                const ImVec2 tp = {std::round(x + side + (right ? -1.f : 1.5f)), std::round(y + space * 0.5f)};
                if (S(kShadow).on) dl->AddText(font, fs, {tp.x + 1.f, tp.y + 1.f}, IM_COL32(0, 0, 0, int(170 * t)), r.name.c_str());
                dl->AddText(font, fs, tp, WithAlpha(col, t), r.name.c_str());
                y += h * t;
                ++i;
            }
            return {width, y - pos.y};
        }
    };
}

using namespace Ui;

namespace Menu
{
    std::vector<Module*> CreateInterfaceModules()
    {
        s_watermark = new WatermarkModule();
        return {s_watermark, new ModuleListModule()};
    }
}

namespace Theme
{
    // The automatic stack starts below the watermark while it sits in its default spot.
    float HudTop()
    {
        if (s_watermark && s_watermark->enabled && s_watermark->hudX < 0.f) return 14.f + s_watermark->hudSize.y + 10.f;
        return 14.f;
    }
}
