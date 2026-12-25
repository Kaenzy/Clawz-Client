// Break Progress: how far the block you're mining is broken, as a cube growing inside it and / or a
// percentage on it. Progress = LocalPlayer's GameMode -> +0x24 breakProgress (0..1, the block breaks
// at 1; 0 when not mining). The mined block is the selected one (World::Selection, its real shape).
#include "common.h"
#include "world.h"

namespace
{
    using namespace ModuleUtil;
    using World::Vec3;

    constexpr uintptr_t kGameMode = Off::kGameMode, kBreakProgress = 0x24;
    struct Box { Vec3 min, max; };

    // Faces / edges of a box: corner index bits x (1), y (2), z (4).
    constexpr int kFaces[6][4] = {{0, 1, 5, 4}, {6, 7, 3, 2}, {1, 0, 2, 3}, {4, 5, 7, 6}, {0, 4, 6, 2}, {5, 1, 3, 7}};
    constexpr int kEdges[12][2] = {{0, 1}, {1, 5}, {5, 4}, {4, 0}, {2, 3}, {3, 7}, {7, 6}, {6, 2}, {0, 2}, {1, 3}, {5, 7}, {4, 6}};
    constexpr float kShade[6] = {0.5f, 1.f, 0.8f, 0.8f, 0.6f, 0.6f}; // Minecraft face light: bottom, top, z sides, x sides

    ImU32 Shade(ImU32 c, float k)
    {
        const auto ch = [&](int s) { return static_cast<ImU32>(((c >> s) & 0xFF) * k) << s; };
        return ch(IM_COL32_R_SHIFT) | ch(IM_COL32_G_SHIFT) | ch(IM_COL32_B_SHIFT) | (c & IM_COL32_A_MASK);
    }

    class BreakProgress : public Module
    {
    public:
        enum { kMode, kColors, kColor, kFillOpacity, kOutline, kTextBackground, kTextSize };
        BreakProgress() : Module("Break Progress", "Shows how far the block you're mining is broken", Category::World)
        {
            settings.push_back(Setting::MakeChoice("Style", 2, {"Growing cube", "Percentage", "Both"})
                                   .Descs({"A cube grows inside the block until it fills it", "The percentage on the block",
                                           "The growing cube with the percentage on it"}));
            settings.push_back(Setting::MakeChoice("Colors", 0, {"Progress", "Custom", "Theme"})
                                   .Descs({"Red while starting, green when almost broken", "Your own color", "Your client theme"}));
            settings.push_back(Setting::MakeColor("Color", IM_COL32(255, 255, 255, 255)).Under(kColors, 1));
            settings.push_back(Setting::MakeSlider("Cube opacity", 35.f, 5.f, 100.f, "%.0f%%").In("CUBE", "Opacity"));
            settings.push_back(Setting::MakeToggle("Cube outline", true).In("CUBE"));
            settings.push_back(Setting::MakeToggle("Text background", true).In("PERCENTAGE"));
            settings.push_back(Setting::MakeSlider("Text size", 16.f, 11.f, 28.f, "%.0f px").In("PERCENTAGE", "Size"));
        }

        bool ShowCube() const { return settings[kMode].choice != 1; }
        bool ShowText() const { return settings[kMode].choice != 0; }
        bool SettingVisible(int i) const override
        {
            if (i == kFillOpacity || i == kOutline) return ShowCube();
            if (i == kTextBackground || i == kTextSize) return ShowText();
            return true;
        }

        // Red -> amber -> green with the progress, or the custom / theme color.
        ImU32 Color(float p, float alpha) const
        {
            switch (settings[kColors].choice)
            {
            case 1: return WithAlpha(settings[kColor].color | IM_COL32_A_MASK, alpha);
            case 2: return Theme::Accent(alpha);
            default:
                return WithAlpha(p < 0.5f ? Lerp(IM_COL32(239, 83, 80, 255), IM_COL32(255, 193, 7, 255), p * 2.f)
                                          : Lerp(IM_COL32(255, 193, 7, 255), IM_COL32(102, 220, 120, 255), (p - 0.5f) * 2.f),
                                 alpha);
            }
        }

        // Live progress of the block being mined (0..1), -1 when not mining.
        float Progress(Box& box) const
        {
            const uintptr_t player = Game::LocalPlayer();
            uintptr_t gm = 0;
            float p = 0.f;
            int face = 0;
            if (!player || !Game::Read(player + kGameMode, gm) || !gm || !Game::Read(gm + kBreakProgress, p) || !(p > 0.f) || p > 1.5f ||
                !World::Selection(box.min, box.max, face))
                return -1.f;
            return std::min(p, 1.f);
        }

        void OnFrame() override
        {
            // Shown value eases toward the game's (it moves once per tick, 20 times a second); fades out
            // when mining stops.
            Box box;
            const float p = Progress(box);
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            if (p >= 0.f)
            {
                if (m_fade <= 0.f || p < m_shown - 0.2f) m_shown = p; // new block: start from its value
                m_shown += (p - m_shown) * (1.f - std::exp(-dt * 25.f));
                m_box = box;
                m_fade = std::min(1.f, m_fade + dt * 8.f);
            }
            else m_fade = std::max(0.f, m_fade - dt * 6.f);
        }

        void OnWorld() override
        {
            if (m_fade <= 0.f || !ShowCube()) return;
            const float p = m_shown, e = 1.f - (1.f - p) * (1.f - p); // ease out: grows fast, settles at full
            const Vec3 c = (m_box.min + m_box.max) * 0.5f, half = (m_box.max - m_box.min) * 0.5f;
            const float k = 0.04f + 0.96f * e, g = 0.004f;
            const Vec3 h = {half.x * k + g, half.y * k + g, half.z * k + g};
            Vec3 v[8];
            for (int i = 0; i < 8; ++i) v[i] = {c.x + ((i & 1) ? h.x : -h.x), c.y + ((i & 2) ? h.y : -h.y), c.z + ((i & 4) ? h.z : -h.z)};
            const ImU32 fill = Color(p, settings[kFillOpacity].value / 100.f * m_fade);
            // Inner cube: drawn through the block (xray), it is inside it.
            for (int f = 0; f < 6; ++f)
            {
                const ImU32 col = Shade(fill, kShade[f]);
                World::Quad(v[kFaces[f][0]], v[kFaces[f][1]], v[kFaces[f][2]], v[kFaces[f][3]], col, col, col, col, true);
            }
            if (!settings[kOutline].on) return;
            const ImU32 line = Color(p, 0.95f * m_fade);
            const Vec3 cam = World::ViewPos();
            for (const auto& edge : kEdges)
            {
                Vec3 a = v[edge[0]], b = v[edge[1]];
                const Vec3 mid = (a + b) * 0.5f, d = b - a, to = mid - cam;
                Vec3 s = {d.y * to.z - d.z * to.y, d.z * to.x - d.x * to.z, d.x * to.y - d.y * to.x};
                const float len = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z), dl = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
                if (len < 1e-6f || dl < 1e-6f) continue;
                const float half = 0.75f * 0.0014f * std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z); // ~1.5 px
                s = s * (half / len);
                const Vec3 cap = d * (half / dl);
                a = a - cap, b = b + cap;
                World::Quad(a - s, b - s, b + s, a + s, line, line, line, line, true);
            }
        }

        void OnWorldOverlay(ImDrawList* dl) override
        {
            if (m_fade <= 0.f || !ShowText()) return;
            ImVec2 at;
            if (!World::Project((m_box.min + m_box.max) * 0.5f, at)) return;
            DrawLabel(dl, at, m_shown, m_fade, settings[kTextSize].value);
        }

        // "47%" pill centred on `at` with a thin rounded progress bar under the text.
        void DrawLabel(ImDrawList* dl, ImVec2 at, float p, float alpha, float size) const
        {
            char text[8];
            snprintf(text, sizeof text, "%d%%", std::min(int(p * 100.f), 100));
            ImFont* font = Theme::Semi();
            const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.f, text);
            const float padX = size * 0.6f, padY = size * 0.3f, barSpace = settings[kTextBackground].on ? size * 0.2f : 0.f;
            const ImVec2 a = {std::round(at.x - ts.x * 0.5f - padX), std::round(at.y - ts.y * 0.5f - padY)};
            const ImVec2 b = {std::round(at.x + ts.x * 0.5f + padX), std::round(at.y + ts.y * 0.5f + padY + barSpace)};
            const float r = (b.y - a.y) * 0.5f;
            if (settings[kTextBackground].on)
            {
                dl->AddRectFilled(a, b, WithAlpha(IM_COL32(12, 12, 18, 255), 0.72f * alpha), r);
                // progress bar: rounded, inset from the pill's rounded ends, on a faint track
                const float x0 = a.x + padX * 0.75f, x1 = b.x - padX * 0.75f, y1 = b.y - std::max(2.f, size * 0.14f), y0 = y1 - 2.f;
                dl->AddRectFilled({x0, y0}, {x1, y1}, WithAlpha(IM_COL32_WHITE, 0.12f * alpha), 1.f);
                if (p > 0.f) dl->AddRectFilled({x0, y0}, {x0 + std::max(2.f, (x1 - x0) * p), y1}, Color(p, alpha), 1.f);
            }
            else dl->AddText(font, size, {std::round(at.x - ts.x * 0.5f) + 1.f, std::round(at.y - ts.y * 0.5f) + 1.f}, WithAlpha(IM_COL32_BLACK, 0.6f * alpha), text);
            const ImU32 col = settings[kTextBackground].on ? WithAlpha(IM_COL32_WHITE, alpha) : Color(p, alpha);
            dl->AddText(font, size, {std::round(at.x - ts.x * 0.5f), std::round(at.y - ts.y * 0.5f)}, col, text);
        }

        // ---- preview: a wire block with the cube growing inside, looping
        bool HasPreview() const override { return true; }
        bool PreviewBackground() const override { return true; }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int, const PreviewInput&) override
        {
            m_time += std::min(ImGui::GetIO().DeltaTime, 0.1f);
            const float cycle = std::fmod(m_time, 2.4f), p = std::min(cycle / 1.9f, 1.f), alpha = cycle > 2.1f ? std::max(0.f, 1.f - (cycle - 2.1f) / 0.3f) : 1.f;
            const float size = std::min(b.x - a.x, b.y - a.y) * 0.24f;
            const ImVec2 center{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f + size * 0.1f};
            const float yaw = 0.62f + m_time * 0.25f, pitch = 0.5f;
            auto project = [&](float x, float y, float z) {
                const float rx = x * std::cos(yaw) - z * std::sin(yaw), rz = x * std::sin(yaw) + z * std::cos(yaw);
                const float ry = y * std::cos(pitch) + rz * std::sin(pitch), d = rz * std::cos(pitch) - y * std::sin(pitch);
                return std::pair<ImVec2, float>{{center.x - rx * size, center.y - ry * size}, d};
            };
            static const float normal[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            auto cube = [&](float k, auto&& face, auto&& edge) {
                std::pair<ImVec2, float> c[8];
                for (int i = 0; i < 8; ++i) c[i] = project((i & 1) ? k : -k, (i & 2) ? k : -k, (i & 4) ? k : -k);
                for (int f = 0; f < 6; ++f)
                    if (project(normal[f][0], normal[f][1], normal[f][2]).second < -0.01f)
                        face(f, c[kFaces[f][0]].first, c[kFaces[f][1]].first, c[kFaces[f][2]].first, c[kFaces[f][3]].first);
                for (const auto& e : kEdges) edge(c[e[0]].first, c[e[1]].first);
            };
            // The block: faint glass box.
            cube(1.f, [&](int f, ImVec2 p0, ImVec2 p1, ImVec2 p2, ImVec2 p3) { dl->AddQuadFilled(p0, p1, p2, p3, IM_COL32(255, 255, 255, int(10 * kShade[f]))); },
                 [&](ImVec2 p0, ImVec2 p1) { dl->AddLine(p0, p1, IM_COL32(255, 255, 255, 50), 1.f); });
            if (ShowCube())
            {
                const float e = 1.f - (1.f - p) * (1.f - p), k = 0.04f + 0.96f * e;
                const ImU32 fill = Color(p, settings[kFillOpacity].value / 100.f * alpha), line = Color(p, 0.95f * alpha);
                const ImDrawListFlags flags = dl->Flags;
                dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
                cube(k, [&](int f, ImVec2 p0, ImVec2 p1, ImVec2 p2, ImVec2 p3) { dl->AddQuadFilled(p0, p1, p2, p3, Shade(fill, kShade[f])); },
                     [&](ImVec2 p0, ImVec2 p1) {
                         if (settings[kOutline].on) dl->AddLine(p0, p1, line, 1.5f);
                     });
                dl->Flags = flags;
            }
            if (ShowText()) DrawLabel(dl, center, p, alpha, settings[kTextSize].value);
        }

    private:
        Box m_box{};
        float m_shown = 0.f, m_fade = 0.f, m_time = 0.f;
    };
}

Module* CreateBreakProgress()
{
    Module* m = new BreakProgress();
    m->available = World::Installed();
    return m;
}
