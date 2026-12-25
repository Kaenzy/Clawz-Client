// Game Chat: moves and resizes the game's own HUD chat, with its look, colors and resource pack font. Placed in the HUD
// editor like every other element; "back to default" there gives the game's own place back. The open chat screen isn't touched.
// hud_screen: "chat_panel" (40% of the width, top left) -> stack panel -> one control per line, each a black image and a
// label. Every image and text the HUD draws is asked for its control (UiTree::Drawing); those below the chat's panel are
// mapped to the new place (chatlayout.h).
#include "common.h"
#include "chatlayout.h"
#include "uitree.h"
#include "ui.h"
#include <mutex>

namespace
{
    using namespace ModuleUtil;

    // Pixels per UI unit (GuiData = ClientInstance +0x650, scale +0x5C, as in centercrosshair.cpp); any thread.
    float GuiScale()
    {
        uintptr_t gui = 0;
        float scale = 0.f;
        if (!Game::ClientInstance() || !Game::Read(Game::ClientInstance() + Off::kGuiData, gui) || !gui || !Game::Read(gui + 0x5C, scale)) return 0.f;
        return scale >= 1.f && scale <= 16.f ? scale : 0.f;
    }

    std::mutex s_lock;
    struct Wanted
    {
        bool on = false, placed = false, growUp = false, background = true;
        float x = 0.f, y = 0.f, scale = 1.f; // px
    } s_wanted;                              // Present thread -> render thread
    struct Seen
    {
        float x = 0.f, y = 0.f, w = 0.f; // px, the game's own place
    } s_seen;                            // render thread -> Present thread
    std::atomic<ULONGLONG> s_linesAt = 0; // when the chat last had lines

    // ---- render thread
    bool s_inHud = false, s_ready = false, s_used = false;
    Wanted s_now;            // for this HUD render
    float s_gui = 0.f;       // px per UI unit
    struct Panel { uintptr_t control; ChatLayout layout; };
    std::vector<Panel> s_panels;                           // the chat's panels in this render
    std::vector<std::pair<uintptr_t, uintptr_t>> s_owners; // this render: a drawn control's parent -> the chat panel above it, 0 = not the chat's

    // The chat's panel above a control: "chat_panel"; in a HUD of a resource pack without one, the outermost "...chat...".
    uintptr_t ChatAbove(uintptr_t control)
    {
        uintptr_t found = 0;
        for (int i = 0; control && i < 24; ++i, control = UiTree::Parent(control))
        {
            const std::string name = UiTree::Name(control);
            if (name == "chat_panel") return control;
            if (name.find("chat") != std::string::npos && name.find("tip") == std::string::npos) found = control;
        }
        return found;
    }
    uintptr_t ChatOf(uintptr_t control)
    {
        const uintptr_t parent = UiTree::Parent(control);
        if (!parent) return 0;
        for (const auto& [p, panel] : s_owners)
            if (p == parent) return panel;
        return s_owners.emplace_back(parent, ChatAbove(parent)).second;
    }

    // Position on the screen, summed up to the root: the cached absolute one can be out of date
    // (UIControl::_setCachedPosition: absolute = the parent's + relative +0x40).
    bool Place(uintptr_t control, float pos[2], float size[2])
    {
        if (!Game::Read(reinterpret_cast<const void*>(control + 0x48), size, 2 * sizeof(float))) return false;
        pos[0] = pos[1] = 0.f;
        for (int i = 0; control && i < 40; ++i, control = UiTree::Parent(control))
        {
            float rel[2]{};
            if (!Game::Read(reinterpret_cast<const void*>(control + 0x40), rel, sizeof rel)) return false;
            pos[0] += rel[0], pos[1] += rel[1];
        }
        return true;
    }
    int Lines(uintptr_t panel, float top, float& bottom) // the panel's stacks' children; where the last one ends
    {
        int n = 0;
        std::vector<uintptr_t> stacks;
        UiTree::Children(panel, stacks);
        for (uintptr_t stack : stacks)
        {
            float at[2]{}, rel[2]{}, size[2]{};
            std::vector<uintptr_t> lines;
            if (!Game::Read(reinterpret_cast<const void*>(stack + 0x40), at, sizeof at)) continue;
            UiTree::Children(stack, lines);
            for (uintptr_t line : lines)
                if (Game::Read(reinterpret_cast<const void*>(line + 0x40), rel, sizeof rel) && Game::Read(reinterpret_cast<const void*>(line + 0x48), size, sizeof size) && size[1] > 0.f)
                    bottom = std::max(bottom, top + at[1] + rel[1] + size[1]), ++n;
        }
        return n;
    }

    // Once per HUD render, at its first draw.
    void Prepare()
    {
        if (s_ready) return;
        s_ready = true;
        {
            std::lock_guard lock(s_lock);
            s_now = s_wanted;
        }
        s_gui = GuiScale();
        s_panels.clear(), s_owners.clear();
        // Placed for half a minute and no chat seen: the HUD's controls, once, for the log.
        static double since = 0.0;
        static bool logged = false;
        if (!s_now.placed || s_linesAt || since == 0.0) since = Seconds();
        else if (!logged && Seconds() - since > 30.0)
        {
            logged = true;
            Log("game chat: no chat in the HUD so far, its controls:");
            UiTree::RequestLog("hud_screen");
        }
    }

    // The layout of the chat the control being drawn belongs to, nullptr = not the chat's (or the module is off).
    const ChatLayout* Chat()
    {
        const uintptr_t control = UiTree::Drawing();
        if (!s_now.on || s_gui <= 0.f) return nullptr;
        if (!control)
        {
            static bool logged = false;
            if (!logged) logged = true, Log("game chat: a draw without a control");
            return nullptr;
        }
        const uintptr_t panel = ChatOf(control);
        if (!panel) return nullptr;
        for (const Panel& p : s_panels)
            if (p.control == panel) return &p.layout;

        float pos[2], size[2];
        if (!Place(panel, pos, size)) return nullptr;
        ChatLayout l;
        l.x = pos[0], l.y = pos[1], l.w = size[0], l.bottom = pos[1];
        const int lines = Lines(panel, pos[1], l.bottom);
        const float k = UiTree::HudStretch(); // a stretched HUD: one unit is k times wider on the screen
        if (s_now.placed) l.Place(s_now.x / (s_gui * k), s_now.y / s_gui, s_now.scale, s_now.growUp);
        s_linesAt = GetTickCount64();
        {
            std::lock_guard lock(s_lock);
            s_seen = {l.x * s_gui * k, l.y * s_gui, l.w * s_gui};
        }
        static int logged = 0;
        static uintptr_t loggedPanel = 0;
        static bool loggedPlaced = false;
        if ((panel != loggedPanel || l.active != loggedPlaced) && logged < 12)
        {
            ++logged, loggedPanel = panel, loggedPlaced = l.active;
            Log("game chat: '%s' at %.1f %.1f, %.1f wide, %d lines to %.1f; %s %.1f %.1f x%.2f", UiTree::Name(panel).c_str(), l.x, l.y, l.w, lines, l.bottom,
                l.active ? "shown at" : "not moved", l.toX, l.toY, l.scale);
        }
        s_panels.push_back({panel, l});
        return &s_panels.back().layout;
    }

    void OnImage(UiDraw::Image* pieces, size_t count)
    {
        if (!s_inHud) return;
        Prepare();
        const ChatLayout* chat = Chat();
        if (!chat) return;
        float left = pieces[0].pos[0], right = left;
        for (const UiDraw::Image* i = pieces; i < pieces + count; ++i) left = std::min(left, i->pos[0]), right = std::max(right, i->pos[0] + i->size[0]);
        const bool background = right - left > chat->w * 0.8f, hide = background && !s_now.background;
        static bool logged = false;
        if (background && !logged) logged = true, Log("game chat: background %.1f wide, %d piece(s)", right - left, static_cast<int>(count));
        for (UiDraw::Image* i = pieces; i < pieces + count; ++i)
        {
            float x1 = i->pos[0] + i->size[0], y1 = i->pos[1] + i->size[1];
            if (hide) i->pos[0] = -20000.f;
            else if (chat->Map(i->pos[0], i->pos[1], x1, y1)) i->size[0] = x1 - i->pos[0], i->size[1] = y1 - i->pos[1];
        }
    }
    void OnText(float* rect, float* measure)
    {
        if (!s_inHud) return;
        Prepare();
        const ChatLayout* chat = Chat();
        if (chat && chat->Map(rect[0], rect[2], rect[1], rect[3])) measure[0] *= chat->scale, measure[1] *= chat->scale;
    }
    void BeforeScreen(uintptr_t, const std::string& name)
    {
        s_inHud = false;
        if (name != "hud_screen") return;
        if (!s_used)
        {
            std::lock_guard lock(s_lock);
            if (!s_wanted.on) return; // never switched on: the game's draw calls stay unhooked
            s_used = true;
        }
        static bool added = false;
        if (!added) added = true, UiTree::AddDrawFilter({&OnImage, &OnText});
        s_inHud = true, s_ready = false;
    }
    void AfterScreen(uintptr_t, const std::string&) { s_inHud = false; }

    class GameChat : public Module
    {
    public:
        GameChat() : Module("Game Chat", "Move the game's chat and change its size, like any other HUD element", Category::Hud) 
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Dark background", true).Desc("The dark strip behind every line"));
        }

        void OnDisable() override
        {
            std::lock_guard lock(s_lock);
            s_wanted.on = false;
        }

        bool DefaultPosition(ImVec2, ImVec2& pos) override
        {
            std::lock_guard lock(s_lock);
            pos = {s_seen.x, s_seen.y};
            return true;
        }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            const float known = GuiScale(), gui = known > 0.f ? known : std::max(1.f, std::floor(display.y / 250.f));
            ImVec2 size;
            {
                std::lock_guard lock(s_lock);
                size = {s_seen.w > 0.f ? s_seen.w : std::floor(display.x * 0.4f), ChatLayout::kBoxHeight * gui};
                // Not placed by the user: the chat stays the game's own.
                s_wanted = {true, hudX >= 0.f, pos.y + size.y * hudScale * 0.5f > display.y * 0.5f, settings[0].on, pos.x, pos.y, hudScale};
            }
            // HUD editor without chat lines on the screen: only a name for the empty box.
            if (preview && GetTickCount64() - s_linesAt > 300) dl->AddText(Theme::Regular(), 13.f, {pos.x + 8.f, pos.y + 6.f}, IM_COL32(255, 255, 255, 110), "Chat");
            return size;
        }

        void OnSettingsPage(float width) override
        {
            if (Theme::Button("##placechat", "Place it in the HUD editor", 0xE7F8 /* screen */, width))
            {
                if (!enabled) Modules::SetEnabled(*this, true);
                Ui::s_hudEdit = true;
            }
        }
    };
}

Module* CreateGameChat()
{
    Module* m = new GameChat();
    m->available = UiTree::Install();
    UiTree::Listen(&BeforeScreen, true);
    UiTree::Listen(&AfterScreen, false);
    return m;
}
