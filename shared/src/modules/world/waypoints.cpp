// Waypoints: beams in the world pass + projected labels; saved to clawz-waypoints.txt next to clawz.cfg.
#include "common.h"
#include "config.h"
#include "world.h"
#include "version.h"

namespace
{
    using namespace ModuleUtil;
    using World::Vec3;

    // ------------------------------------------------------------ Waypoints
    constexpr ImU32 kWaypointColors[] = {IM_COL32(110, 160, 255, 255), IM_COL32(255, 110, 130, 255), IM_COL32(120, 230, 150, 255),
                                         IM_COL32(255, 200, 90, 255), IM_COL32(190, 130, 255, 255), IM_COL32(90, 220, 230, 255)};
    const char* kDimensionNames[] = {"Overworld", "Nether", "The End"};

    class Waypoints : public Module
    {
    public:
        Waypoints() : Module("Waypoints", "Marked places with a beam and distance, plus your last death", Category::World)
        {
            settings.push_back(Setting::MakeKey("Add waypoint key", 0));
            settings.push_back(Setting::MakeToggle("Death waypoint", true));
            settings.push_back(Setting::MakeToggle("Beam", true));
            settings.push_back(Setting::MakeToggle("Show distance", true));
            settings.push_back(Setting::MakeSlider("Label size", 1.f, 0.7f, 1.6f, "%.1fx"));
            settings.push_back(Setting::MakeSlider("Max distance", 2000.f, 50.f, 10000.f, "%.0f m"));
            Load();
        }

        void OnFrame() override
        {
            const uintptr_t p = Game::LocalPlayer();
            const int key = settings[0].key;
            const bool down = key && State::keyDown[key] && InWorldInput();
            if (down && !m_keyWasDown && p) Add(p, nullptr);
            m_keyWasDown = down;

            // Death: health drops to 0 -> mark where it happened (once per death).
            float hp = 0.f, maxHp = 0.f;
            if (p && Game::Health(p, hp, maxHp))
            {
                if (hp <= 0.f && m_alive && settings[1].on)
                {
                    SYSTEMTIME t;
                    GetLocalTime(&t);
                    char name[32];
                    snprintf(name, sizeof name, "Death %02d:%02d", t.wHour, t.wMinute);
                    // Keep only the latest death point.
                    m_points.erase(std::remove_if(m_points.begin(), m_points.end(), [](const Point& w) { return w.death; }), m_points.end());
                    Add(p, name, true);
                }
                m_alive = hp > 0.f;
            }
        }

        void OnWorld() override
        {
            if (!settings[2].on) return;
            const uintptr_t p = Game::LocalPlayer();
            if (!p) return;
            const int dim = Game::Dimension(p);
            for (const Point& w : m_points)
            {
                if (w.dim != dim) continue;
                const Vec3 c{w.x + 0.5f, static_cast<float>(w.y), w.z + 0.5f};
                const float dist = World::Distance(c);
                if (dist > settings[5].value || dist < 1.5f) continue;
                // Beam: two crossed vertical quads fading upwards, drawn over everything.
                const float h = 160.f, s = std::clamp(dist * 0.006f, 0.12f, 1.5f);
                const ImU32 bottom = WithAlpha(w.color, 0.45f), top = WithAlpha(w.color, 0.f);
                for (int k = 0; k < 2; ++k)
                {
                    const Vec3 d = k ? Vec3{s, 0, 0} : Vec3{0, 0, s};
                    World::Quad(c - d, c + d, c + d + Vec3{0, h, 0}, c - d + Vec3{0, h, 0}, bottom, bottom, top, top, true);
                }
            }
        }

#if CLAWZ_WORLD_LAYER
        void OnWorldOverlay(ImDrawList* dl) override
#else
        void OnOverlay(ImDrawList* dl) override
#endif
        {
            const uintptr_t p = Game::LocalPlayer();
            if (!p || !World::Ready()) return;
            const int dim = Game::Dimension(p);
            const float scale = settings[4].value;
            for (const Point& w : m_points)
            {
                if (w.dim != dim) continue;
                const Vec3 c{w.x + 0.5f, w.y + 1.4f, w.z + 0.5f};
                const float dist = World::Distance(c);
                ImVec2 s;
                if (dist > settings[5].value || !World::Project(c, s)) continue;
                char label[64];
                if (settings[3].on) snprintf(label, sizeof label, "%s  %.0fm", w.name, dist);
                else snprintf(label, sizeof label, "%s", w.name);
                ImFont* font = Theme::Semi();
                const float size = 15.f * scale;
                const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.f, label);
                const float padX = 10.f * scale, padY = 5.f * scale, dot = 4.f * scale;
                const ImVec2 a{s.x - (ts.x + dot * 2.f + padX * 2.5f) * 0.5f, s.y - ts.y - padY * 2.f};
                const ImVec2 b{a.x + ts.x + dot * 2.f + padX * 2.5f, s.y};
                dl->AddRectFilled(a, b, Theme::kHudBg, 7.f * scale);
                dl->AddRect(a, b, WithAlpha(w.color, 0.5f), 7.f * scale);
                dl->AddCircleFilled({a.x + padX + dot, (a.y + b.y) * 0.5f}, dot, w.color, 16);
                dl->AddText(font, size, {a.x + padX * 1.5f + dot * 2.f, a.y + padY}, Theme::kText, label);
            }
        }

        void OnSettingsPage(float width) override
        {
            Theme::Section("WAYPOINTS");
            const uintptr_t p = Game::LocalPlayer();
            if (Theme::Button("##addwp", "Add waypoint here", 0xE710 /* plus */, width) && p) Add(p, nullptr);
            ImGui::Dummy({0, 4});
            m_hover.resize(m_points.size());
            int remove = -1;
            for (size_t i = 0; i < m_points.size(); ++i)
            {
                Point& w = m_points[i];
                char id[24], desc[96];
                snprintf(id, sizeof id, "wp%zu", i);
                Vec3 eye;
                const bool here = p && Game::Dimension(p) == w.dim && World::EntityPos(p, eye);
                const float dx = eye.x - w.x, dy = eye.y - kEyeHeight - w.y, dz = eye.z - w.z;
                if (here) snprintf(desc, sizeof desc, "%d, %d, %d  ·  %.0f m away", w.x, w.y, w.z, std::sqrt(dx * dx + dy * dy + dz * dz));
                else snprintf(desc, sizeof desc, "%d, %d, %d  ·  %s", w.x, w.y, w.z, kDimensionNames[std::clamp(w.dim, 0, 2)]);
                const int r = Theme::ListRow(id, w.name, desc, w.color, m_hover[i], width);
                if (r == 1) // click: next color
                {
                    int idx = 0;
                    for (int k = 0; k < IM_ARRAYSIZE(kWaypointColors); ++k)
                        if (kWaypointColors[k] == w.color) idx = k;
                    w.color = kWaypointColors[(idx + 1) % IM_ARRAYSIZE(kWaypointColors)];
                    Save();
                }
                else if (r == 2) remove = static_cast<int>(i);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f); // list rows sit 6 px apart
            }
            if (remove >= 0)
            {
                m_points.erase(m_points.begin() + remove);
                Save();
            }
            if (m_points.empty()) ImGui::TextDisabled("  No waypoints yet. Bind a key or use the button above.");
        }

    private:
        struct Point
        {
            char name[32];
            int x, y, z, dim;
            ImU32 color;
            bool death;
        };
        std::vector<Point> m_points;
        std::vector<float> m_hover;
        bool m_keyWasDown = false, m_alive = true;

        void Add(uintptr_t player, const char* name, bool death = false)
        {
            Vec3 eye;
            if (!World::EntityPos(player, eye)) return;
            Point w{};
            if (name) snprintf(w.name, sizeof w.name, "%s", name);
            else snprintf(w.name, sizeof w.name, "Waypoint %d", NextNumber());
            w.x = static_cast<int>(std::floor(eye.x));
            w.y = static_cast<int>(std::floor(eye.y - kEyeHeight + 0.01f));
            w.z = static_cast<int>(std::floor(eye.z));
            w.dim = Game::Dimension(player);
            w.color = death ? IM_COL32(255, 90, 90, 255) : kWaypointColors[m_points.size() % IM_ARRAYSIZE(kWaypointColors)];
            w.death = death;
            m_points.push_back(w);
            Save();
            Theme::Notify(w.name, true);
        }

        int NextNumber() const
        {
            int n = 1;
            for (const Point& w : m_points)
            {
                int k = 0;
                if (sscanf_s(w.name, "Waypoint %d", &k) == 1) n = std::max(n, k + 1);
            }
            return n;
        }

        // clawz-waypoints.txt next to clawz.cfg: name|x|y|z|dim|color|death
        std::wstring File() const { return Config::Directory() + L"clawz-waypoints.txt"; }
        void Save() const
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, File().c_str(), L"wb") || !f) return;
            for (const Point& w : m_points) fprintf(f, "%s|%d|%d|%d|%d|%08X|%d\n", w.name, w.x, w.y, w.z, w.dim, w.color, w.death ? 1 : 0);
            fclose(f);
        }
        void Load()
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, File().c_str(), L"rb") || !f) return;
            char line[160];
            while (fgets(line, sizeof line, f))
            {
                Point w{};
                char* bar = strchr(line, '|');
                if (!bar) continue;
                *bar = 0;
                snprintf(w.name, sizeof w.name, "%s", line);
                int death = 0;
                if (sscanf_s(bar + 1, "%d|%d|%d|%d|%X|%d", &w.x, &w.y, &w.z, &w.dim, &w.color, &death) >= 5)
                {
                    w.death = death != 0;
                    m_points.push_back(w);
                }
            }
            fclose(f);
        }
    };
}

Module* CreateWaypoints()
{
    Module* m = new Waypoints();
    m->available = World::Installed();
    return m;
}
