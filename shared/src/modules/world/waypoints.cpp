// Waypoints: beams in the world pass + projected labels; saved to clawz-waypoints.txt next to clawz.cfg.
#include "common.h"
#include "config.h"
#include "world.h"
#include "version.h"
#include "form.h"
#include <utility>

namespace
{
    using namespace ModuleUtil;
    using World::Vec3;

    // ------------------------------------------------------------ Waypoints
    constexpr ImU32 kWaypointColors[] = {IM_COL32(110, 160, 255, 255), IM_COL32(255, 110, 130, 255), IM_COL32(120, 230, 150, 255),
                                         IM_COL32(255, 200, 90, 255), IM_COL32(190, 130, 255, 255), IM_COL32(90, 220, 230, 255)};
    constexpr float kBeamDistance = 128.f; // blocks
    ImU32 Shade(ImU32 c, float k)
    {
        const auto channel = [&](int shift) { return static_cast<ImU32>(((c >> shift) & 0xFF) * k) << shift; };
        return channel(0) | channel(8) | channel(16) | (c & 0xFF000000);
    }
    ImU32 Brighter(ImU32 c, float k) // toward white
    {
        const auto channel = [&](int shift) { const float v = static_cast<float>((c >> shift) & 0xFF); return static_cast<ImU32>(v + (255.f - v) * k) << shift; };
        return channel(0) | channel(8) | channel(16) | (c & 0xFF000000);
    }
    const char* const kDimensionNames[] = {"Overworld", "Nether", "The End"};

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
                    for (int i = static_cast<int>(m_points.size()) - 1; i >= 0; --i)
                        if (m_points[i].death) Remove(i);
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
                const Vec3 cam = World::ViewPos(), base{w.x + 0.5f, static_cast<float>(w.y), w.z + 0.5f};
                const float away = std::hypot(cam.x - base.x, cam.z - base.z), range = std::min(kBeamDistance, settings[5].value);
                if (away < range) Beam(base, cam, away, w.color, std::min(1.f, (range - away) / (range * 0.2f)));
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
            if (m_editing == kNew) Editor(width);
            else if (Theme::Button("##addwpat", "Add by coordinates", 0xE707 /* map pin */, width)) EditNew(p);
            ImGui::Dummy({0, 4});
            m_hover.resize(m_points.size());
            int remove = -1;
            for (size_t i = 0; i < m_points.size(); ++i)
            {
                if (m_editing == static_cast<int>(i))
                {
                    Editor(width);
                    continue;
                }
                Point& w = m_points[i];
                char id[24], desc[96];
                snprintf(id, sizeof id, "wp%zu", i);
                Vec3 eye;
                const bool here = p && Game::Dimension(p) == w.dim && World::EntityPos(p, eye);
                const float dx = eye.x - w.x, dy = eye.y - kEyeHeight - w.y, dz = eye.z - w.z;
                const float away = here ? std::sqrt(dx * dx + dy * dy + dz * dz) : 0.f;
                if (here) snprintf(desc, sizeof desc, "%d, %d, %d  ·  %.0f m%s", w.x, w.y, w.z, away, away > settings[5].value ? ", over max distance" : " away");
                else snprintf(desc, sizeof desc, "%d, %d, %d  ·  %s", w.x, w.y, w.z, kDimensionNames[std::clamp(w.dim, 0, 2)]);
                const int r = Theme::ListRow(id, w.name, desc, w.color, m_hover[i], width, true, true);
                if (r == 1) // click: next color
                {
                    int idx = 0;
                    for (int k = 0; k < IM_ARRAYSIZE(kWaypointColors); ++k)
                        if (kWaypointColors[k] == w.color) idx = k;
                    w.color = kWaypointColors[(idx + 1) % IM_ARRAYSIZE(kWaypointColors)];
                    Save();
                }
                else if (r == 2) remove = static_cast<int>(i);
                else if (r == 3) Edit(static_cast<int>(i));
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f); // list rows sit 6 px apart
            }
            if (remove >= 0)
            {
                Remove(remove);
                Save();
            }
            if (m_points.empty()) ImGui::TextDisabled("  No waypoints yet. Bind a key or use the buttons above.");
        }

    private:
        // A thin bright column with a transparent border around it, fading upwards. Blocks and mobs in front hide it. Only
        // near waypoints have one (kBeamDistance, fading out), farther ones keep their label. At most 4 quads, no motion.
        static void Beam(const Vec3& base, const Vec3& cam, float away, ImU32 color, float alpha)
        {
            const float dx = cam.x - base.x, dz = cam.z - base.z, top = base.y + 160.f;
            const float grow = std::max(1.f, away / 40.f); // far away it keeps its width on the screen, else it flickers
            const auto column = [&](float r, ImU32 c, float strength) {
                const auto side = [&](float ax, float az, float bx, float bz, float shade) {
                    const ImU32 low = WithAlpha(Shade(c, shade), alpha * strength), high = low & 0x00FFFFFF;
                    World::Quad({ax, base.y, az}, {bx, base.y, bz}, {bx, top, bz}, {ax, top, az}, low, low, high, high);
                };
                const float x = base.x + std::copysign(r, dx), z = base.z + std::copysign(r, dz); // the two sides facing the camera
                if (std::fabs(dx) > r) side(x, base.z - r, x, base.z + r, 1.f);
                if (std::fabs(dz) > r) side(base.x - r, z, base.x + r, z, 0.8f);
            };
            column(0.085f * grow, color, 0.25f);
            column(0.03f * grow, Brighter(color, 0.3f), 0.85f);
        }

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

        // The open editor: a waypoint's index, kNew = a waypoint that isn't in the list yet, kNone = closed.
        static constexpr int kNone = -1, kNew = -2;
        int m_editing = kNone, m_editDim = 0;
        char m_editName[32] = "", m_editPos[3][16] = {};
        int m_editFocus = kNone; // field that gets the cursor in the next frame: 0 name, 1..3 X Y Z
        int m_editShow = 0; // frames left in which the page scrolls to the editor (its size counts from the second on)
        bool m_editTried = false;

        void Remove(int i)
        {
            m_points.erase(m_points.begin() + i);
            if (m_editing == i) m_editing = kNone;
            else if (m_editing > i) --m_editing;
        }

        void OpenEditor(int target, const Point& w)
        {
            m_editing = target, m_editDim = std::clamp(w.dim, 0, 2);
            m_editFocus = 0, m_editShow = 3, m_editTried = false;
            snprintf(m_editName, sizeof m_editName, "%s", w.name);
            const int pos[] = {w.x, w.y, w.z};
            for (int k = 0; k < 3; ++k) snprintf(m_editPos[k], sizeof m_editPos[k], "%d", pos[k]);
        }
        void Edit(int i) { OpenEditor(i, m_points[i]); }
        void EditNew(uintptr_t player) // starts with where the player is
        {
            Point w{};
            const bool known = player && Here(player, w);
            snprintf(w.name, sizeof w.name, "Waypoint %d", NextNumber());
            OpenEditor(kNew, w);
            if (!known) for (char* text : m_editPos) *text = 0;
        }

        // A coordinate as typed ("-120", "64.5") -> its block.
        static bool ParseCoordinate(const char* text, int& out)
        {
            char* end = nullptr;
            const double v = strtod(text, &end);
            if (end == text || *end || !(std::fabs(v) <= 30000000.0)) return false;
            out = static_cast<int>(std::floor(v));
            return true;
        }

        void Editor(float width)
        {
            static const std::vector<const char*> dimensions(std::begin(kDimensionNames), std::end(kDimensionNames));
            static const char* const axes[] = {"X", "Y", "Z"};
            const float inner = Theme::CardInner(width), gap = 6.f, third = std::floor((inner - gap * 2.f) / 3.f);
            int pos[3];
            bool good[3];
            for (int k = 0; k < 3; ++k) good[k] = ParseCoordinate(m_editPos[k], pos[k]);
            const bool named = m_editName[strspn(m_editName, " ")] != 0;

            ImGui::PushID("wpedit");
            Theme::BeginCard(width);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {gap, 8.f});
            const int focus = std::exchange(m_editFocus, kNone);
            bool save = Theme::TextField("name", nullptr, "Name", m_editName, sizeof m_editName, inner, false, m_editTried && !named, focus == 0);
            for (int k = 0; k < 3; ++k)
            {
                if (k) ImGui::SameLine();
                save |= Theme::TextField(axes[k], axes[k], "0", m_editPos[k], sizeof m_editPos[k], third, true, !good[k] && (m_editTried || m_editPos[k][0]),
                                         focus == k + 1);
            }
            if (const int d = Theme::Choice("dimension", dimensions, m_editDim, inner); d >= 0) m_editDim = d;
            const int button = Theme::Buttons("buttons", m_editing == kNew ? "Add" : "Save", "Cancel", inner);
            ImGui::PopStyleVar();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetStyle().ItemSpacing.y - 8.f); // the card expects the page's spacing after its last widget
            Theme::EndCard(m_editShow > 0);
            if (m_editShow > 0) --m_editShow;
            ImGui::PopID();

            if (button == 2 || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) m_editing = kNone;
            else if (save || button == 1)
            {
                m_editTried = true;
                if (!named || !good[0] || !good[1] || !good[2]) // red outline, cursor in the first wrong one
                {
                    m_editFocus = !named ? 0 : !good[0] ? 1 : !good[1] ? 2 : 3;
                    return;
                }
                const bool added = m_editing == kNew;
                if (added)
                {
                    const ImU32 color = NextColor();
                    m_points.push_back({});
                    m_points.back().color = color;
                }
                Point& w = added ? m_points.back() : m_points[m_editing];
                snprintf(w.name, sizeof w.name, "%s", m_editName + strspn(m_editName, " "));
                w.x = pos[0], w.y = pos[1], w.z = pos[2], w.dim = m_editDim;
                w.death = false; // an edited death point is the player's own now: the next death leaves it alone
                m_editing = kNone;
                Save();
                if (added) Theme::Notify(w.name, true);
            }
        }

        // Where the player stands, as a waypoint's block and dimension.
        static bool Here(uintptr_t player, Point& w)
        {
            Vec3 eye;
            if (!World::EntityPos(player, eye)) return false;
            w.x = static_cast<int>(std::floor(eye.x));
            w.y = static_cast<int>(std::floor(eye.y - kEyeHeight + 0.01f));
            w.z = static_cast<int>(std::floor(eye.z));
            w.dim = Game::Dimension(player);
            return true;
        }
        ImU32 NextColor() const { return kWaypointColors[m_points.size() % IM_ARRAYSIZE(kWaypointColors)]; }

        void Add(uintptr_t player, const char* name, bool death = false)
        {
            Point w{};
            if (!Here(player, w)) return;
            if (name) snprintf(w.name, sizeof w.name, "%s", name);
            else snprintf(w.name, sizeof w.name, "Waypoint %d", NextNumber());
            w.color = death ? IM_COL32(255, 90, 90, 255) : NextColor();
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
