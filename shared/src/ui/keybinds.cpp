// Keybinds: every key the client listens to (menu key, module keys, key settings), the conflict check
// shown next to a bind (two binds on one key), and the Keybinds window opened from Settings.
#include "ui.h"

namespace Ui
{
    namespace
    {
        struct Bind
        {
            int* key;          // null = the menu key (State::menuKey)
            Module* module;    // null = the menu key
            const char* what;  // "Toggle", "Hold", or the key setting's title
            std::string title; // shown name
        };

        std::vector<Bind> AllBinds()
        {
            std::vector<Bind> out;
            out.push_back({nullptr, nullptr, "Opens and closes the menu", "Menu"});
            for (Module* m : Modules::All())
            {
                if (!m->internal) out.push_back({&m->key, m, m->holdKey ? (m->keyHint ? m->keyHint : "Hold to use") : "Turns it on and off", m->name});
                for (Setting& s : m->settings)
                    if (s.type == Setting::Type::Key && !s.shownKey) out.push_back({&s.key, m, s.Title(), m->name});
                std::vector<Module::ExtraKey> extra;
                m->ExtraKeys(extra);
                for (const Module::ExtraKey& k : extra) out.push_back({k.key, m, k.what, m->name});
            }
            return out;
        }

        int s_menuShadow = 0; // the window edits the (atomic) menu key through this copy
        float s_keybindsT = 0.f;
        int s_keybindsFilter = 0; // 0 bound, 1 all
    }

    // Another bind on key `vk` than `self` (a module / setting key, null = the menu key): its name, or null.
    const char* KeyConflict(const int* self, int vk)
    {
        static std::string name;
        if (!vk) return nullptr;
        for (Module* m : Modules::All())
            for (const Setting& s : m->settings)
                if (&s.key == self && s.shownKey) return nullptr;
        for (const Bind& b : AllBinds())
            if (b.key != self && (b.key ? *b.key : State::menuKey.load()) == vk)
            {
                name = b.title;
                return name.c_str();
            }
        return nullptr;
    }

    // "Also bound to Zoom" for a conflicting bind (the text lives until the next call).
    const char* KeyConflictText(const int* self, int vk)
    {
        static char text[128];
        const char* other = KeyConflict(self, vk);
        if (!other) return nullptr;
        snprintf(text, sizeof text, "Also bound to %s", other);
        return text;
    }

    void WarnKeyConflict(const int* self, int vk)
    {
        if (self == &s_menuShadow) self = nullptr;
        if (const char* other = KeyConflict(self, vk))
        {
            char sub[128];
            snprintf(sub, sizeof sub, "Also bound to %s", other);
            NotifyInfo("Key used twice", sub, 0xE7BA /* warning */, 3.f);
        }
    }

    bool BeginOverlay(const char* id, const char* title, const char* sub, bool& open, float& t, ImVec2 panelPos, ImVec2 panelSize, float alpha, ImRect& area, ImVec2 size)
    {
        t = Approach(t, open ? 1.f : 0.f, open ? 6.f : 9.f);
        if (t <= 0.f) return false;
        const float e = EaseOutCubic(t);
        const float w = std::min(size.x, panelSize.x - 80.f), h = std::min(size.y, panelSize.y - 60.f);
        const ImVec2 p = {std::round(panelPos.x + (panelSize.x - w) * 0.5f), std::round(panelPos.y + (panelSize.y - h) * 0.5f + (1.f - e) * 16.f)};
        const ImVec2 q = {p.x + w, p.y + h};

        // Dim the panel behind; a click there closes the window.
        ImGui::SetNextWindowPos(panelPos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(panelSize, ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha * e);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
        ImGui::Begin(id, nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground |
                         ImGuiWindowFlags_NoSavedSettings | (open ? 0 : ImGuiWindowFlags_NoInputs));
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImDrawList* dl = ImGui::GetWindowDrawList();
        TrackDrawList(dl);
        dl->AddRectFilled(panelPos, {panelPos.x + panelSize.x, panelPos.y + panelSize.y}, Fade(IM_COL32(5, 5, 9, 150)), kRadius);
        ImGui::SetCursorScreenPos(panelPos);
        ImGui::SetNextItemAllowOverlap(); // or it keeps the clicks from the card's own buttons
        if (ImGui::InvisibleButton("##overlaydim", panelSize) && !State::bindingKey &&
            !ImRect(p, q).Contains(ImGui::GetIO().MouseClickedPos[0]))
            open = false;

        dl->PushClipRectFullScreen();
        OuterShadow(dl, p, q, 16.f, Fade(IM_COL32(0, 0, 0, 150)), 36.f, 12.f);
        dl->PopClipRect();
        dl->AddRectFilled(p, q, Fade(kBg0), 16.f);
        dl->AddRect(p, q, Fade(kLine2), 16.f);

        // Header: title, subtitle, close button.
        const float pad = 20.f, x0 = p.x + pad, x1 = q.x - pad;
        const float titleH = TextSize(s_fontSemi, 19.f, "Ag").y;
        dl->AddText(s_fontSemi, 19.f, {x0 - 1.f, p.y + 18.f}, Fade(kT1), title);
        dl->AddText(s_fontRegular, 12.f, {x0, p.y + 18.f + titleH + 1.f}, Fade(kT3), sub);
        {
            const ImVec2 cp = {x1 - 28.f, p.y + 16.f};
            ImGui::SetCursorScreenPos(cp);
            const bool clicked = ImGui::InvisibleButton("##overlayclose", {28.f, 28.f});
            float& hover = *ImGui::GetStateStorage()->GetFloatRef(ImGui::GetItemID(), 0.f);
            hover = Approach(hover, ImGui::IsItemHovered() ? 1.f : 0.f, 10.f);
            dl->AddRectFilled(cp, {cp.x + 28.f, cp.y + 28.f}, Fade(WithAlpha(IM_COL32(255, 255, 255, 14), hover)), 8.f);
            IconText(dl, {cp.x + 14.f, cp.y + 14.f}, 0xE711 /* close */, 11.f, Fade(Mix(kT3, kT1, hover)));
            if (clicked && !State::bindingKey) open = false;
        }
        area = {x0, p.y + 18.f + titleH + 1.f + 16.f + 14.f, x1, q.y - 16.f};
        return true;
    }
    void EndOverlay()
    {
        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    float BeginOverlayList(const ImRect& area)
    {
        const float mx = 10.f, my = 6.f;
        ImGui::SetCursorScreenPos({area.Min.x - mx, area.Min.y - my});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {mx, my});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8.f, 10.f});
        ImGui::BeginChild("##overlaylist", {area.GetWidth() + mx * 2.f, area.GetHeight() + my * 2.f}, ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoBackground);
        TrackDrawList(ImGui::GetWindowDrawList());
        ImGui::PushFont(s_fontRegular, 12.f);
        return ImGui::GetContentRegionAvail().x;
    }
    void EndOverlayList()
    {
        ImGui::PopFont();
        ImGui::Dummy({0, 2});
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
    }

    // Keybinds window: the binds by category; click a key to change it.
    void KeybindsWindow(ImVec2 panelPos, ImVec2 panelSize, float alpha)
    {
        ImRect area;
        if (!BeginOverlay("##clawzbinds", "Keybinds", "Click a key to change it. Keys used twice are marked.", s_keybindsOpen, s_keybindsT, panelPos, panelSize, alpha, area)) return;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float x0 = area.Min.x, x1 = area.Max.x;

        // Filter + conflict summary.
        std::vector<Bind> binds = AllBinds();
        int conflicts = 0;
        for (const Bind& b : binds)
            if (KeyConflict(b.key, b.key ? *b.key : State::menuKey.load()) && (!b.module || b.module->available)) ++conflicts;
        float y = area.Min.y;
        ImGui::SetCursorScreenPos({x0, y});
        static const std::vector<const char*> filters = {"Bound keys", "All modules"};
        const int f = Segmented("##bindsfilter", filters, s_keybindsFilter, 240.f);
        if (f >= 0) s_keybindsFilter = f;
        if (conflicts)
        {
            char text[48];
            snprintf(text, sizeof text, "%d %s", conflicts, conflicts == 1 ? "conflict" : "conflicts");
            const ImVec2 ts = TextSize(s_fontMedium, 12.f, text);
            const float th = 22.f, tw = ts.x + 34.f;
            const ImVec2 tp = {x1 - tw, y + 3.f}, tq = {x1, y + 3.f + th};
            dl->AddRectFilled(tp, tq, Fade(WithAlpha(kAmber, 0.12f)), th * 0.5f);
            dl->AddRect(tp, tq, Fade(WithAlpha(kAmber, 0.35f)), th * 0.5f);
            IconText(dl, {tp.x + 14.f, tp.y + th * 0.5f}, 0xE7BA /* warning */, 11.f, Fade(kAmber));
            dl->AddText(s_fontMedium, 12.f, {tp.x + 26.f, std::round(tp.y + (th - ts.y) * 0.5f)}, Fade(kAmber), text);
        }
        y += 28.f + 14.f;

        // The list: one section per category (menu key first).
        const float cw = BeginOverlayList({x0, y, x1, area.Max.y});
        int shown = 0;
        for (int c = -1; c < static_cast<int>(Category::Count); ++c)
        {
            bool header = false;
            for (Bind& b : binds)
            {
                const int cat = b.module ? static_cast<int>(b.module->category) : -1;
                if (cat != c) continue;
                if (s_keybindsFilter == 0 && b.key && !*b.key) continue;
                if (b.module && !b.module->available) continue;
                if (!header)
                {
                    char label[32];
                    snprintf(label, sizeof label, "%s", c < 0 ? "Client" : Modules::CategoryName(static_cast<Category>(c)));
                    for (char* ch = label; *ch; ++ch) *ch = static_cast<char>(toupper(static_cast<unsigned char>(*ch)));
                    SectionLabel(label);
                    header = true;
                }
                char id[32];
                snprintf(id, sizeof id, "##bind%p", static_cast<void*>(b.key));
                float& hover = *ImGui::GetStateStorage()->GetFloatRef(ImGui::GetID(id), 0.f);
                if (!b.key)
                {
                    // The menu key is atomic: edited through a copy, written back once the capture ends
                    // (it can't be cleared).
                    int& shadow = s_menuShadow;
                    static bool pending = false;
                    if (!(State::bindingKey && s_bindTarget == &shadow))
                    {
                        if (pending && shadow) State::menuKey = shadow;
                        pending = false;
                        shadow = State::menuKey;
                    }
                    KeyRow(id, b.title.c_str(), b.what, shadow, hover, cw, KeyConflictText(nullptr, shadow));
                    if (State::bindingKey && s_bindTarget == &shadow) pending = true;
                }
                else KeyRow(id, b.title.c_str(), b.what, *b.key, hover, cw, KeyConflictText(b.key, *b.key));
                ++shown;
            }
        }
        if (!shown) EmptyState("No keys bound yet", "Bind a key on a module's page, or show all modules", cw, 0xE765);
        EndOverlayList();
        EndOverlay();
    }
}
