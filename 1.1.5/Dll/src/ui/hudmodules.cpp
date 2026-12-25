// Watermark and Module List: HUD modules that use the menu's gradient helpers.
#include "ui.h"

namespace Ui
{
    // ---------------------------------------------------------------- HUD: watermark + module list
    // Both are regular HUD modules (movable in the HUD editor) but live here because they use the
    // menu's gradient helpers. They are on by default and not shown in the module list themselves.
    class WatermarkModule : public Module
    {
    public:
        WatermarkModule() : Module("Watermark", "Client name with version, FPS and time", Category::Hud)
        {
            hud = true;
            listed = false;
            enabled = true;
            switchAnim = 1.f;
            settings.push_back(Setting::MakeToggle("Show FPS", true));
            settings.push_back(Setting::MakeToggle("Show time", true));
        }
        bool DefaultPosition(ImVec2, ImVec2& pos) override
        {
            pos = {14.f, 14.f};
            return true;
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool) override
        {
            ImGuiIO& io = ImGui::GetIO();
            char info[64];
            int n = snprintf(info, sizeof info, "%s", CLIENT_VERSION);
            if (S(0).on) n += snprintf(info + n, sizeof info - n, "  ·  %d fps", int(State::fps + 0.5f));
            if (S(1).on)
            {
                SYSTEMTIME st;
                GetLocalTime(&st);
                snprintf(info + n, sizeof info - n, "  ·  %02d:%02d", st.wHour, st.wMinute);
            }
            // [logo badge] Clawz  |  1.1.5 · 144 fps · 13:25
            const float h = 38.f, nameSize = 21.f, infoSize = 15.f;
            ImVec2 ns = TextSize(s_fontTitle, nameSize, CLIENT_NAME);
            ImVec2 s = TextSize(s_fontSemi, infoSize, info);
            ImVec2 p = pos;
            ImVec2 q = {p.x + 8 + 24 + 10 + ns.x + 14 + 1 + 14 + s.x + 14, p.y + h};
            dl->AddRectFilled({p.x, p.y + 3}, {q.x, q.y + 3}, IM_COL32(0, 0, 0, 70), 10.f);
            dl->AddRectFilled(p, q, IM_COL32(13, 13, 19, 235), 10.f);
            dl->AddRect(p, q, IM_COL32(255, 255, 255, 16), 10.f);

            ImVec2 b = {p.x + 8, p.y + 7}, be = {b.x + 24, b.y + 24};
            Gradient(dl, b, be, A1(), A2(), [&] { dl->AddRectFilled(b, be, IM_COL32_WHITE, 7.f); });
            CatHead(dl, {b.x + 12, b.y + 12.5f}, 17.5f, IM_COL32_WHITE, IM_COL32(44, 26, 66, 255));

            float x = be.x + 10;
            GradientText(dl, s_fontTitle, nameSize, {x, p.y + (h - ns.y) * 0.5f}, CLIENT_NAME, A1(), A2(), 1.f);
            x += ns.x + 14;
            dl->AddRectFilled({x, p.y + 11}, {x + 1, q.y - 11}, IM_COL32(255, 255, 255, 28));
            x += 15;
            dl->AddText(s_fontSemi, infoSize, {x, p.y + (h - s.y) * 0.5f}, IM_COL32(178, 178, 196, 255), info);
            return {q.x - p.x, h};
        }
    };
    WatermarkModule* s_watermark;

    class ModuleListModule : public Module
    {
    public:
        ModuleListModule() : Module("Module List", "Enabled modules listed on screen", Category::Hud)
        {
            hud = true;
            listed = false;
            enabled = true;
            switchAnim = 1.f;
            settings.push_back(Setting::MakeChoice("Text color", 0, {"Wave", "Accent", "White"}));
            settings.push_back(Setting::MakeToggle("Background", true));
            settings.push_back(Setting::MakeToggle("Accent bar", true));
        }
        bool DefaultPosition(ImVec2 display, ImVec2& pos) override
        {
            pos = {display.x - 12.f - hudSize.x, 12.f}; // top-right; size from last frame
            return true;
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const float fs = 18.f;
            struct Row { const char* name; float anim; ImVec2 size; };
            static std::vector<Row> rows; // reused every frame, no per-frame allocation
            rows.clear();
            for (Module* m : Modules::All())
                if (m->listed && m->switchAnim > 0.f) rows.push_back({m->name, m->switchAnim, TextSize(s_fontSemi, fs, m->name)});
            if (rows.empty() && preview)
                for (const char* n : {"Fullbright", "Keystrokes", "Zoom"}) rows.push_back({n, 1.f, TextSize(s_fontSemi, fs, n)});
            std::sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.size.x > y.size.x; });

            // Rows hug the side of the screen the list sits on.
            const bool right = hudX < 0.f || hudRight;
            float width = 0.f;
            for (const Row& r : rows) width = std::max(width, r.size.x + 22.f);
            float y = pos.y;
            int i = 0;
            for (const Row& r : rows)
            {
                const float t = EaseOutCubic(r.anim);
                const float w = r.size.x + 22.f, h = r.size.y + 9.f;
                const float x = right ? pos.x + width - w * t : pos.x - w * (1.f - t);
                ImU32 col = S(0).choice == 0 ? AccentWave(-i * 0.55f) : S(0).choice == 1 ? A1() : kText;
                if (S(1).on) dl->AddRectFilled({x, y}, {x + w, y + h}, IM_COL32(10, 10, 16, int(185 * t)));
                if (S(2).on)
                {
                    const float bx = right ? x + w - 2.5f : x;
                    dl->AddRectFilled({bx, y}, {bx + 2.5f, y + h}, WithAlpha(col, t));
                }
                dl->AddText(s_fontSemi, fs, {x + (right ? 10.f : 12.5f), y + 4}, WithAlpha(col, t), r.name);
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
