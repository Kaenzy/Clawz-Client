// Resource Packs: switch the global resource packs from Clawz's menu, also in a world or on a server
// (the vanilla screen refuses: "You cannot change Resource Packs while playing in a world."). Apply
// writes global_resource_packs.json and runs the game's own loadGlobalPacks (game/packs.cpp), which
// reloads all resources; a loading screen covers that reload.
//
// Unlocking the vanilla screen instead (byte patches on its seven inline "in a world?" checks) was
// tried and broke it: empty pack lists, missing icons, leaving it dropped to the main menu and the
// next world crashed. Clawz's own list never touches that screen.
#include "common.h"
#include "packs.h"
#include "icons.h"

namespace
{
    using namespace ModuleUtil;

    using ReloadFn = void(__fastcall*)(void* game, void* packManager, bool force, void* unused);
    ReloadFn oReload = nullptr;

    // The reload blocks the game thread for a moment (~0.7 s), so a loading screen drawn afterwards
    // would come too late. When the reload is called on the render thread (where the game runs its
    // frame and our overlay), the hook parks it; the overlay fades the loading screen in and then runs
    // the reload itself, so the frozen frame on screen is the loading screen.
    struct Pending
    {
        void* game;
        void* packManager;
        bool force;
        void* unused;
    };
    Pending s_pending{};
    std::atomic<bool> s_hasPending = false, s_defer = false, s_running = false;
    std::atomic<DWORD> s_renderThread = 0;
    std::atomic<double> s_reloadAt = -1.0; // a reload that ran straight away (other thread / no screen)

    void __fastcall hkReload(void* game, void* packManager, bool force, void* unused)
    {
        // The game reloads by itself when joining / leaving a world (world packs): no loading screen
        // or rebuild for those, only for the switch this module started.
        if (!Packs::Applying())
        {
            oReload(game, packManager, force, unused);
            return;
        }
        if (s_defer && !s_running && GetCurrentThreadId() == s_renderThread)
        {
            Log("packs: resource reload (deferred behind the loading screen)");
            s_pending = {game, packManager, force, unused};
            s_hasPending = true;
            return;
        }
        Log("packs: resource reload");
        Packs::SnapshotTextures();
        s_reloadAt = Seconds();
        oReload(game, packManager, force, unused);
    }

    void RunPending()
    {
        if (!s_hasPending.exchange(false)) return;
        s_running = true;
        Packs::SnapshotTextures();
        oReload(s_pending.game, s_pending.packManager, s_pending.force, s_pending.unused);
        s_running = false;
        Log("packs: reload done");
    }

    class PackChanger : public Module
    {
    public:
        // The loading screen is not optional: besides hiding the freeze, it hides the pause screen
        // bounce that re-binds the HUD textures (visible for a frame without it).
        PackChanger() : Module("Resource Packs", "Change resource packs anywhere, even in a world or on a server", Category::Render)
        {
            warning = "Experimental · bugs may occur";
        }

        void OnDisable() override
        {
            s_defer = false;
            RunPending();
            m_shown = 0.f;
            m_start = -1.0;
        }

        bool SettingsPageFirst() const override { return true; }

        void OnSettingsPage(float width) override
        {
            const std::vector<Packs::Info>& installed = Packs::Installed();
            if (!m_dirty) // follow the file (vanilla screen, other tools) until the user edits the list
            {
                m_order.clear();
                for (const Packs::Info& p : installed)
                    if (p.priority >= 0) m_order.push_back(p.uuid);
            }
            auto find = [&](const std::string& uuid) -> const Packs::Info* {
                for (const Packs::Info& p : installed)
                    if (p.uuid == uuid) return &p;
                return nullptr;
            };
            auto icon = [](const Packs::Info& p) { return Icons::File(("pack:" + p.uuid).c_str(), p.dir + L"pack_icon"); };

            if (m_dirty)
            {
                const bool can = Packs::CanApply();
                const int action = Theme::ActionCard("rpapply", "Unapplied changes",
                                                     can ? "Apply to reload the game's textures" : "Join a world or open the main menu first",
                                                     "Apply", "Undo", width);
                if (action == 1 && can)
                {
                    std::vector<const Packs::Info*> active;
                    for (const std::string& id : m_order)
                        if (const Packs::Info* p = find(id)) active.push_back(p);
                    if (!enabled) Modules::SetEnabled(*this, true); // the loading screen and the rebuild run in OnOverlay
                    if (enabled && Packs::Apply(active)) m_dirty = false;
                }
                else if (action == 2) m_dirty = false;
            }

            Theme::Section("ACTIVE  ·  TOP ONE WINS");
            std::vector<std::string> order = m_order;
            for (size_t i = 0; i < m_order.size(); ++i)
            {
                const Packs::Info* p = find(m_order[i]);
                if (!p) continue;
                char id[64], desc[200];
                snprintf(id, sizeof id, "rpa%s", p->uuid.c_str());
                snprintf(desc, sizeof desc, "%s%s", i == 0 ? "Top priority" : ("Priority " + std::to_string(i + 1)).c_str(),
                         p->desc.empty() ? "" : ("  ·  " + p->desc).c_str());
                const unsigned buttons[] = {i > 0 ? 0xE70Eu /* up */ : 0u, i + 1 < m_order.size() ? 0xE70Du /* down */ : 0u, 0xE711u /* remove */};
                switch (Theme::IconRow(id, icon(*p), p->name.c_str(), desc, buttons, 3, true, m_hover[p->uuid], width))
                {
                case 1: std::swap(order[i], order[i - 1]); break;
                case 2: std::swap(order[i], order[i + 1]); break;
                case 3: order.erase(order.begin() + i); break;
                }
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f); // list rows sit 6 px apart
            }
            if (m_order.empty()) ImGui::TextColored(ImColor(Theme::kTextDim), "  No packs active: the game uses its default textures");

            Theme::Section("AVAILABLE");
            bool any = false;
            for (const Packs::Info& p : installed)
            {
                if (std::find(m_order.begin(), m_order.end(), p.uuid) != m_order.end()) continue;
                any = true;
                char id[64];
                snprintf(id, sizeof id, "rpi%s", p.uuid.c_str());
                const unsigned add[] = {0xE710u /* add */};
                if (Theme::IconRow(id, icon(p), p.name.c_str(), p.desc.empty() ? "Click to activate" : p.desc.c_str(), add, 1, false,
                                   m_hover[p.uuid], width) >= 0)
                    order.insert(order.begin(), p.uuid); // new packs go on top, like the vanilla screen
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f);
            }
            if (!any)
                ImGui::TextColored(ImColor(Theme::kTextDim), installed.empty() ? "  No resource packs installed" : "  Every installed pack is active");
            if (order != m_order)
            {
                m_order = std::move(order);
                m_dirty = true;
            }
        }

        void OnOverlay(ImDrawList*) override
        {
            s_renderThread = GetCurrentThreadId();
            s_defer = true;
            const float dt = ImGui::GetIO().DeltaTime;
            const double now = Seconds();

            const double ranAt = s_reloadAt.exchange(-1.0);
            const bool pending = s_hasPending;
            if ((pending || ranAt >= 0.0) && (m_start < 0.0 || m_done))
            {
                if (m_shown <= 0.f) m_progress = 0.f; // a reload during the fade-out keeps the bar
                m_start = now;
                m_done = false;
                m_smooth = 0.f;
                m_covered = 0;
                m_rebuilt = false;
                m_bounce = 0;
            }
            if (m_start < 0.0) return;

            if (pending)
            {
                // Cover first: run the parked reload once the screen has been fully shown for two frames.
                m_progress += (0.2f - m_progress) * (1.f - std::exp(-6.f * dt));
                if (m_shown >= 1.f && ++m_covered > 2)
                {
                    RunPending();
                    m_smooth = 0.f;
                }
            }
            else if (!m_done)
            {
                // The reload's queued tasks keep frames hitching for a while; they are over once frames
                // have been smooth for a moment (20 s at most). Then the world's chunk meshes, built
                // with the old atlas, are rebuilt, and that settles the same way.
                // Open screens (HUD, inventory) keep the old item atlas for their icons until re-bound; a pause
                // screen pushed and popped under the loading screen (as Esc, Esc) does that.
                m_smooth = dt < 1.f / 30.f ? m_smooth + dt : 0.f;
                if (m_bounce > 0 && ++m_bounce > 4)
                {
                    Packs::PauseBounceEnd();
                    m_bounce = 0;
                    m_smooth = 0.f;
                }
                else if (m_bounce == 0 && (m_smooth > 0.35f || now - m_start > 20.0))
                {
                    if (!m_rebuilt && Packs::RebuildWorld())
                    {
                        m_smooth = 0.f;
                        if (Packs::PauseBounceBegin()) m_bounce = 1;
                    }
                    else m_done = true;
                    m_rebuilt = true;
                }
                m_progress += (0.9f - m_progress) * (1.f - std::exp(-3.f * dt));
            }
            else
            {
                m_progress = Approach(m_progress, 1.f, 2.f);
            }

            const bool visible = !m_done || m_progress < 1.f;
            m_shown = Approach(m_shown, visible ? 1.f : 0.f, visible ? 5.f : 3.f);
            if (m_shown <= 0.f && m_done)
            {
                m_start = -1.0;
                return;
            }
            // Foreground list: over the HUD modules drawn after this one too.
            Draw(ImGui::GetForegroundDrawList(), Ease(m_shown), static_cast<float>(now - m_start));
        }

    private:
        void Draw(ImDrawList* dl, float a, float t)
        {
            const ImVec2 size = ImGui::GetIO().DisplaySize;
            dl->AddRectFilled({0, 0}, size, IM_COL32(9, 9, 14, int(255 * a)));

            const float cx = size.x * 0.5f, cy = size.y * 0.5f;
            const float lift = (1.f - a) * 10.f;

            // Logo: accent tile with the cat head, softly breathing.
            const float pulse = 0.5f + 0.5f * std::sin(t * 3.f);
            const float tile = 44.f;
            const ImVec2 lo(cx - tile * 0.5f, cy - 92.f + lift), hi(lo.x + tile, lo.y + tile);
            dl->AddRectFilled({lo.x - 6, lo.y - 6}, {hi.x + 6, hi.y + 6}, Theme::Accent(0.10f * pulse * a), 16.f);
            dl->AddRectFilled(lo, hi, Theme::Accent(a), 12.f);
            Theme::CatHead(dl, {cx, lo.y + tile * 0.5f + 1.f}, 31.f, IM_COL32(255, 255, 255, int(255 * a)), IM_COL32(44, 26, 66, int(255 * a)));
            ImFont* title = Theme::Title();

            Text(dl, title, 26.f, cy - 26.f + lift, Theme::kText, a, "Reloading resources");
            Text(dl, Theme::Regular(), 15.f, cy + 10.f + lift, Theme::kTextDim, a, "Applying your resource packs");

            // Progress bar.
            const float w = 300.f, h = 4.f, y = cy + 48.f + lift;
            dl->AddRectFilled({cx - w * 0.5f, y}, {cx + w * 0.5f, y + h}, IM_COL32(255, 255, 255, int(22 * a)), h);
            const float fill = std::max(w * std::clamp(m_progress, 0.f, 1.f), h);
            dl->AddRectFilled({cx - w * 0.5f, y}, {cx - w * 0.5f + fill, y + h}, Theme::Accent(a), h);

            char pct[16];
            snprintf(pct, sizeof pct, "%d%%", int(std::clamp(m_progress, 0.f, 1.f) * 100.f + 0.5f));
            Text(dl, Theme::Semi(), 13.f, y + 14.f, Theme::kTextDim, a, pct);
        }

        static void Text(ImDrawList* dl, ImFont* font, float px, float y, ImU32 color, float a, const char* text)
        {
            const ImVec2 s = font->CalcTextSizeA(px, FLT_MAX, 0, text);
            const float x = ImGui::GetIO().DisplaySize.x * 0.5f - s.x * 0.5f;
            const ImU32 c = (color & 0x00FFFFFF) | (ImU32(((color >> 24) & 0xFF) * a) << 24);
            dl->AddText(font, px, {std::floor(x), std::floor(y)}, c, text);
        }

        std::vector<std::string> m_order; // edited active list, highest priority first
        bool m_dirty = false;
        std::unordered_map<std::string, float> m_hover;
        double m_start = -1.0;
        bool m_done = true;
        float m_smooth = 0.f, m_progress = 0.f, m_shown = 0.f;
        int m_covered = 0;
        bool m_rebuilt = false;
        int m_bounce = 0; // frames since the pause screen was pushed (0 = none)
    };
}

Module* CreatePackChanger()
{
    Module* m = new PackChanger();
    void* reload = Modules::FindPattern(
        "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 60 F8 FF FF 48 81 EC A0 08 00 00 48 C7 45 70 FE FF FF FF");
    Hook(reload, &hkReload, reinterpret_cast<void**>(&oReload), "resource reload");

    return m;
}
