// The menu panel: sidebar (logo, tabs, active config), the module grid (header, search, filter,
// cards, key hints) and the inspector (selected module: preview, settings, keybind, reset). The
// Settings and Configs tabs use the grid and inspector area as one page.
#include "ui.h"
#include "version.h"

namespace Ui
{
    namespace
    {
        constexpr float kNavH = 34.f, kNavGap = 2.f, kChipH = 46.f;
        Module* s_lastInspected = nullptr;
        float s_navHover[10] = {}, s_chipHover = 0.f;

        // Every draw list the panel used this frame and where its vertices started (open animation).
        struct ListStart { ImDrawList* dl; int start, cmd; };
        std::vector<ListStart> s_lists;
        void Track(ImDrawList* dl) { s_lists.push_back({dl, dl->VtxBuffer.Size, std::max(dl->CmdBuffer.Size - 1, 0)}); }

        // Scale everything the panel drew (vertices and clip rects) around `center`.
        void ScaleTracked(ImVec2 center, float scale)
        {
            if (scale == 1.f) return;
            auto sc = [&](float v, float c) { return c + (v - c) * scale; };
            for (const ListStart& l : s_lists)
            {
                ScaleVerts(l.dl, l.start, center, scale);
                for (int i = l.cmd; i < l.dl->CmdBuffer.Size; ++i)
                {
                    ImVec4& r = l.dl->CmdBuffer[i].ClipRect;
                    r = {sc(r.x, center.x), sc(r.y, center.y), sc(r.z, center.x), sc(r.w, center.y)};
                }
            }
        }


        // While the panel is laid out: the clip area ImGui starts every window with, as it must be before ScaleTracked so
        // that it ends up as exactly the picture. With the picture itself the clip edge moved into a scaled down panel,
        // which is laid out larger than it is shown (low resolutions, small menu size near an edge), and cut it off.
        class LayoutArea
        {
        public:
            LayoutArea(ImVec2 center, float scale) : m_view(ImGui::GetMainViewport()), m_pos(m_view->Pos), m_size(m_view->Size), m_full(ImGui::GetDrawListSharedData()->ClipRectFullscreen)
            {
                const ImVec2 a = {center.x + (m_pos.x - center.x) / scale, center.y + (m_pos.y - center.y) / scale};
                m_view->Pos = a;
                m_view->Size = {m_size.x / scale, m_size.y / scale};
                ImGui::GetDrawListSharedData()->ClipRectFullscreen = {a.x, a.y, a.x + m_view->Size.x, a.y + m_view->Size.y};
            }
            ~LayoutArea()
            {
                m_view->Pos = m_pos, m_view->Size = m_size;
                ImGui::GetDrawListSharedData()->ClipRectFullscreen = m_full;
            }
            LayoutArea(const LayoutArea&) = delete;
            LayoutArea& operator=(const LayoutArea&) = delete;

        private:
            ImGuiViewport* m_view;
            ImVec2 m_pos, m_size;
            ImVec4 m_full;
        };
    }
    void TrackDrawList(ImDrawList* dl) { Track(dl); }
    namespace
    {
        bool InList(const std::vector<Module*>& list, const Module* m) { return std::find(list.begin(), list.end(), m) != list.end(); }

        // Sidebar row: icon, label, optional count on the right. The active row's background is the
        // sliding indicator (drawn by the caller).
        bool NavItem(ImDrawList* dl, ImVec2 p, float w, int tab, unsigned icon, const char* label, const char* count)
        {
            ImGui::SetCursorScreenPos(p);
            ImGui::PushID(300 + tab);
            const bool clicked = ImGui::InvisibleButton("##nav", {w, kNavH});
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            float& hover = s_navHover[tab];
            hover = Approach(hover, hovered ? 1.f : 0.f, 9.f);
            const bool active = s_tab == tab;
            if (!active && hover > 0.f) dl->AddRectFilled(p, {p.x + w, p.y + kNavH}, Fade(WithAlpha(IM_COL32(255, 255, 255, 10), hover)), 9.f);
            const float cy = p.y + kNavH * 0.5f;
            IconText(dl, {p.x + 17.f, cy}, icon, 14.f, Fade(active ? A1() : Mix(kT3, kT2, hover)));
            const ImVec2 ls = TextSize(s_fontMedium, 13.f, label);
            dl->AddText(s_fontMedium, 13.f, {p.x + 34.f, std::round(cy - ls.y * 0.5f)}, Fade(active ? kT1 : Mix(kT2, kT1, hover)), label);
            if (count)
            {
                const ImVec2 cs = TextSize(s_fontMono, 11.f, count);
                dl->AddText(s_fontMono, 11.f, {p.x + w - 10.f - cs.x, std::round(cy - cs.y * 0.5f)}, Fade(kT3), count);
            }
            return clicked;
        }

        // First module shown on a tab (selected when switching to it).
        Module* FirstOf(int tab)
        {
            for (Module* m : Modules::All())
                if (!m->internal && (tab == kPinnedTab ? m->pinned : static_cast<int>(m->category) == tab)) return m;
            return nullptr;
        }

        void OpenTab(int tab)
        {
            if (s_tab == tab && !s_search[0] && !s_moduleWindow) return;
            s_moduleWindow = false; // classic layout: back from a module page
            s_tab = tab;
            s_tabT = 0.f;
            s_search[0] = 0;
            if (tab < kSettingsTab || tab == kPinnedTab)
            {
                const bool fits = s_editing && (tab == kPinnedTab ? s_editing->pinned : static_cast<int>(s_editing->category) == tab);
                if (!fits) s_editing = FirstOf(tab);
            }
        }

        void Sidebar(ImDrawList* dl, ImVec2 wp, ImVec2 size)
        {
            const float x = wp.x + 12.f, w = kSidebarW - 24.f;

            // Logo: accent tile with the cat in ink, name and version beside it.
            const ImVec2 tp = {wp.x + 18.f, wp.y + 18.f}, tq = {tp.x + 32.f, tp.y + 32.f};
            Shadow(dl, {tp.x + 3, tp.y + 5}, {tq.x - 3, tq.y}, 9.f, Fade(A1(0.4f)), 5, 9.f);
            dl->AddRectFilled(tp, tq, Fade(A1()), 9.f);
            CatHead(dl, {tp.x + 16.f, tp.y + 16.8f}, 22.f, Fade(Ink()), Fade(A1()));
            const float nameH = TextSize(s_fontSemi, 16.f, "Ag").y, verH = TextSize(s_fontMono, 10.f, "Ag").y;
            const float ty = std::round(tp.y + (32.f - nameH - 1.f - verH) * 0.5f);
            dl->AddText(s_fontSemi, 16.f, {tq.x + 10.f, ty}, Fade(kT1), CLIENT_NAME);
            dl->AddText(s_fontMono, 10.f, {tq.x + 10.f, ty + nameH + 1.f}, Fade(kT3), "v" CLAWZ_VERSION " \xC2\xB7 " CLIENT_VERSION);

            Caps(dl, {wp.x + 22.f, wp.y + 68.f}, Fade(kT3), "MODULES", 10.f);

            // Rows: the categories and Pinned at the top, Configs and Settings at the bottom above the
            // active-config chip.
            const float top = wp.y + 86.f;
            const float chipY = wp.y + size.y - 12.f - kChipH;
            const float settingsY = chipY - 8.f - kNavH, configsY = settingsY - kNavGap - kNavH;
            auto rowY = [&](int tab) {
                if (tab == kSettingsTab) return settingsY;
                if (tab == kConfigsTab) return configsY;
                return top + (tab == kPinnedTab ? kSettingsTab : tab) * (kNavH + kNavGap);
            };

            // Sliding indicator behind the active row.
            const float target = rowY(s_tab) - wp.y;
            if (s_indicatorY < 0.f) s_indicatorY = target;
            s_indicatorY = Damp(s_indicatorY, target, 18.f);
            dl->AddRectFilled({x, wp.y + s_indicatorY}, {x + w, wp.y + s_indicatorY + kNavH}, Fade(A1(0.13f)), 9.f);

            char count[16];
            for (int i = 0; i < kSettingsTab; ++i)
            {
                int on = 0, total = 0;
                for (Module* m : Modules::All())
                    if (!m->internal && static_cast<int>(m->category) == i) ++total, on += m->enabled;
                snprintf(count, sizeof count, "%d/%d", on, total);
                if (NavItem(dl, {x, rowY(i)}, w, i, kCategoryIcons[i], Modules::CategoryName(static_cast<Category>(i)), count)) OpenTab(i);
            }
            {
                int on = 0, total = 0;
                for (Module* m : Modules::All())
                    if (m->pinned) ++total, on += m->enabled;
                snprintf(count, sizeof count, "%d/%d", on, total);
                if (NavItem(dl, {x, rowY(kPinnedTab)}, w, kPinnedTab, kIconPin, "Pinned", total ? count : nullptr)) OpenTab(kPinnedTab);
            }

            if (NavItem(dl, {x, configsY}, w, kConfigsTab, kIconConfigs, "Configs", nullptr)) OpenTab(kConfigsTab);
            if (NavItem(dl, {x, settingsY}, w, kSettingsTab, kIconSettings, "Settings", nullptr)) OpenTab(kSettingsTab);

            // Active config chip (opens Configs).
            const ImVec2 cp = {x, chipY}, cq = {x + w, chipY + kChipH};
            ImGui::SetCursorScreenPos(cp);
            if (ImGui::InvisibleButton("##configchip", {w, kChipH})) OpenTab(kConfigsTab);
            s_chipHover = Approach(s_chipHover, ImGui::IsItemHovered() ? 1.f : 0.f, 9.f);
            dl->AddRectFilled(cp, cq, Fade(Mix(kS2, kS4, s_chipHover)), 11.f);
            dl->AddRect(cp, cq, Fade(Mix(kLine, kLine2, s_chipHover)), 11.f);
            const std::string& active = Config::ActiveProfile();
            const bool modified = !active.empty() && Config::ActiveModified();
            const ImVec2 dc = {cp.x + 15.f, cp.y + kChipH * 0.5f};
            const ImU32 dot = active.empty() ? kT3 : modified ? kAmber : A1();
            dl->AddCircleFilled(dc, 7.5f, Fade(WithAlpha(dot, 0.16f)), 24);
            dl->AddCircleFilled(dc, 3.5f, Fade(dot), 16);
            const char* title = active.empty() ? "No config" : active.c_str();
            const char* sub = active.empty() ? "Save one in Configs" : modified ? "Unsaved changes" : "Active config";
            const float h1 = TextSize(s_fontSemi, 12.f, "Ag").y, h2 = TextSize(s_fontRegular, 11.f, "Ag").y;
            const float tyc = std::round(cp.y + (kChipH - h1 - 1.f - h2) * 0.5f);
            TextEllipsis(dl, s_fontSemi, 12.f, {cp.x + 30.f, tyc}, Fade(kT1), title, w - 30.f - 28.f);
            dl->AddText(s_fontRegular, 11.f, {cp.x + 30.f, tyc + h1 + 1.f}, Fade(kT3), sub);
            IconText(dl, {cq.x - 16.f, dc.y}, 0xE8CB /* sort (up/down) */, 11.f, Fade(Mix(kT3, kT2, s_chipHover)));
        }

        // "All | Enabled" filter beside the search field.
        void Filter(ImDrawList* dl, ImVec2 p, float h)
        {
            const char* labels[] = {"All", "Enabled"};
            float x = p.x + 3.f;
            for (int i = 0; i < 2; ++i)
            {
                const ImVec2 ls = TextSize(s_fontMedium, 12.f, labels[i]);
                const float bw = ls.x + 20.f;
                const ImVec2 a = {x, p.y + 3.f}, b = {x + bw, p.y + h - 3.f};
                ImGui::SetCursorScreenPos(a);
                ImGui::PushID(400 + i);
                if (ImGui::InvisibleButton("##filter", {bw, b.y - a.y})) s_onlyEnabled = i == 1;
                const bool over = ImGui::IsItemHovered();
                ImGui::PopID();
                const bool sel = s_onlyEnabled == (i == 1);
                if (sel) dl->AddRectFilled(a, b, Fade(kS4), 7.f);
                dl->AddText(s_fontMedium, 12.f, {std::round(a.x + 10.f), std::round(a.y + (b.y - a.y - ls.y) * 0.5f)}, Fade(sel ? kT1 : over ? kT2 : kT3), labels[i]);
                x = b.x + 2.f;
            }
        }

        float FilterWidth()
        {
            return 3.f + TextSize(s_fontMedium, 12.f, "All").x + 20.f + 2.f + TextSize(s_fontMedium, 12.f, "Enabled").x + 20.f + 3.f;
        }

        void SearchBox(ImDrawList* dl, ImVec2 p, ImVec2 size)
        {
            const ImVec2 q = {p.x + size.x, p.y + size.y};
            s_searchFocus = Approach(s_searchFocus, State::textInput ? 1.f : 0.f, 8.f);
            dl->AddRectFilled(p, q, Fade(kS2), 9.f);
            dl->AddRect(p, q, Fade(Mix(kLine, A1(0.6f), s_searchFocus)), 9.f);
            const float cy = p.y + size.y * 0.5f;
            IconText(dl, {p.x + 16.f, cy}, kIconSearch, 12.f, Fade(Mix(kT3, A1(), s_searchFocus)));

            // Right end: "/" hint while empty, a clear button while there is text.
            const bool hasText = s_search[0] != 0;
            float right = q.x - 12.f;
            if (hasText)
            {
                const ImVec2 cc = {q.x - 17.f, cy};
                ImGui::SetCursorScreenPos({cc.x - 10.f, cc.y - 10.f});
                if (ImGui::InvisibleButton("##clearsearch", {20.f, 20.f})) s_search[0] = 0;
                const bool over = ImGui::IsItemHovered();
                dl->AddCircleFilled(cc, 8.f, Fade(over ? kS4 : kS3), 20);
                const float r = 3.5f;
                const ImU32 xc = Fade(over ? kT1 : kT2);
                dl->AddLine({cc.x - r, cc.y - r}, {cc.x + r, cc.y + r}, xc, 1.5f);
                dl->AddLine({cc.x - r, cc.y + r}, {cc.x + r, cc.y - r}, xc, 1.5f);
                right = cc.x - 14.f;
            }
            else if (!State::textInput)
            {
                const ImVec2 ks = KbdSize("/", 10.f);
                Kbd(dl, {q.x - 9.f - ks.x, std::round(cy - ks.y * 0.5f)}, "/", Fade(kT3), 10.f);
                right = q.x - 9.f - ks.x - 6.f;
            }

            ImGui::PushFont(s_fontRegular, 13.f);
            const float fh = ImGui::GetFontSize();
            ImGui::SetCursorScreenPos({p.x + 30.f, std::round(cy - fh * 0.5f - 3.f)});
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, A1(0.35f));
            ImGui::PushStyleColor(ImGuiCol_TextDisabled, kT3);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, 3});
            ImGui::SetNextItemWidth(right - (p.x + 30.f));
            if (s_focusSearch) ImGui::SetKeyboardFocusHere(), s_focusSearch = false;
            ImGui::InputTextWithHint("##search", "Search", s_search, sizeof s_search);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
            ImGui::PopFont();
        }

        // "Edit HUD layout" link under the HUD grid.
        void HintRow(ImDrawList* dl, ImVec2 p, float w)
        {
            const float h = 24.f;
            {
                const char* label = "Edit HUD layout";
                const ImVec2 ls = TextSize(s_fontMedium, 12.f, label);
                const float bw = ls.x + 16.f + 22.f;
                const ImVec2 bp = {p.x - 6.f, p.y - 3.f};
                ImGui::SetCursorScreenPos(bp);
                if (ImGui::InvisibleButton("##edithud", {bw, h + 6.f})) s_hudEdit = true;
                const bool over = ImGui::IsItemHovered();
                if (over) dl->AddRectFilled(bp, {bp.x + bw, bp.y + h + 6.f}, Fade(kS3), 9.f);
                IconText(dl, {bp.x + 16.f, p.y + h * 0.5f}, 0xE7F8 /* screen */, 12.f, Fade(A1()));
                dl->AddText(s_fontMedium, 12.f, {bp.x + 30.f, std::round(p.y + (h - ls.y) * 0.5f)}, Fade(over ? kT1 : kT2), label);
            }
        }

        // Module grid column.
        void Grid(ImDrawList* dl, ImVec2 a, ImVec2 b, const std::vector<Module*>& list, bool searching, float alpha)
        {
            const float pad = 22.f, x0 = a.x + pad, x1 = b.x - pad;
            char sub[96];
            int on = 0;
            for (Module* m : list) on += m->enabled;
            const char* title = searching ? "Search" : s_tab == kPinnedTab ? "Pinned" : Modules::CategoryName(static_cast<Category>(s_tab));
            if (searching) snprintf(sub, sizeof sub, "%d result%s", int(list.size()), list.size() == 1 ? "" : "s");
            else snprintf(sub, sizeof sub, "%d of %d modules on", on, int(list.size()));
            const float titleH = TextSize(s_fontSemi, 21.f, "Ag").y;
            dl->AddText(s_fontSemi, 21.f, {x0 - 1.f, a.y + 18.f}, Fade(kT1), title);
            dl->AddText(s_fontRegular, 12.f, {x0, a.y + 18.f + titleH + 1.f}, Fade(kT3), sub);
            const float headBottom = std::round(a.y + 18.f + titleH + 1.f + TextSize(s_fontRegular, 12.f, "Ag").y);

            // Search + filter, bottom-aligned with the subtitle.
            const float ctrlH = 32.f, fw = FilterWidth();
            const float titleW = std::max(TextSize(s_fontSemi, 21.f, title).x, TextSize(s_fontRegular, 12.f, sub).x);
            const float sw = std::clamp(x1 - x0 - fw - 8.f - titleW - 20.f, 120.f, 190.f);
            const ImVec2 fp = {x1 - fw, std::round(headBottom - ctrlH + 2.f)};
            dl->AddRectFilled(fp, {x1, fp.y + ctrlH}, Fade(kS2), 9.f);
            dl->AddRect(fp, {x1, fp.y + ctrlH}, Fade(kLine), 9.f);
            Filter(dl, fp, ctrlH);
            SearchBox(dl, {fp.x - 8.f - sw, fp.y}, {sw, ctrlH});

            // HUD tab: "Edit HUD layout" link at the bottom; the scrolling grid above.
            const bool hudLink = s_tab == static_cast<int>(Category::Hud) && !searching;
            const float hintY = b.y - 16.f - 24.f;
            if (hudLink) HintRow(dl, {x0, hintY}, x1 - x0);
            const float gy0 = headBottom + 16.f, gy1 = hudLink ? hintY - 10.f : b.y - 18.f;

            const float m = 6.f; // room for the selected card's ring
            ImGui::SetCursorScreenPos({x0 - m, gy0 - m});
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha * EaseOutCubic(s_tabT));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {m, m});
            ImGui::BeginChild("##grid", {x1 - x0 + m * 2.f, gy1 - gy0 + m * 2.f}, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
            Track(ImGui::GetWindowDrawList());
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (1.f - EaseOutCubic(s_tabT)) * 14.f);
            const float width = ImGui::GetContentRegionAvail().x;
            if (!list.empty()) ModuleGrid(list, width);
            else if (searching) EmptyState("No results", "Try a different search", width, kIconSearch);
            else if (s_onlyEnabled) EmptyState("Nothing on here", "Turn a module on or show all of them", width);
            else if (s_tab == kPinnedTab) EmptyState("Nothing pinned yet", "Middle-click a module to keep it here", width);
            else EmptyState("Nothing here yet", "Modules for this category are coming soon", width);
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
        }

        // Inspector column: the selected module.
        void Inspector(ImDrawList* dl, ImVec2 a, ImVec2 b, float alpha, bool page = false)
        {
            Module* m = s_editing;
            if (m != s_lastInspected) s_lastInspected = m, s_inspectT = 0.f;
            s_inspectT = Approach(s_inspectT, 1.f, 5.f);
            const float e = EaseOutCubic(s_inspectT);
            // Classic layout: the module's page fills the grid area, "< Category"
            // back link on top; the preview lives in the dock beside the panel.
            const float pad = page ? 22.f : 20.f, x0 = a.x + pad, x1 = b.x - pad, w = x1 - x0;
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha * e);
            if (!m)
            {
                ImGui::SetCursorScreenPos({x0, a.y + 120.f});
                ImGui::PushID("##noselection");
                EmptyState("No module selected", "Pick one on the left to see its settings", w, kIconSettings);
                ImGui::PopID();
                ImGui::PopStyleVar();
                return;
            }

            // Header: category (page: back link), name, description, switch.
            const float top = a.y + (page ? 16.f : 20.f);
            char cat[32];
            snprintf(cat, sizeof cat, "%s", Modules::CategoryName(m->category));
            if (page)
            {
                static float backHover = 0.f;
                const char* back = s_search[0] ? "Search" : s_tab == kPinnedTab ? "Pinned" : cat;
                const ImVec2 ts = TextSize(s_fontMedium, 12.f, back);
                const ImVec2 bp = {x0 - 6.f, top - 4.f}, bs = {ts.x + 30.f, 22.f};
                ImGui::SetCursorScreenPos(bp);
                if (ImGui::InvisibleButton("##back", bs)) s_moduleWindow = false;
                backHover = Approach(backHover, ImGui::IsItemHovered() ? 1.f : 0.f, 10.f);
                dl->AddRectFilled(bp, {bp.x + bs.x, bp.y + bs.y}, Fade(WithAlpha(IM_COL32(255, 255, 255, 10), backHover)), 7.f);
                IconText(dl, {bp.x + 12.f, bp.y + bs.y * 0.5f}, 0xE76B /* chevron left */, 10.f, Fade(Mix(kT3, kT1, backHover)));
                dl->AddText(s_fontMedium, 12.f, {bp.x + 22.f, std::round(bp.y + (bs.y - ts.y) * 0.5f)}, Fade(Mix(kT2, kT1, backHover)), back);
            }
            else
            {
                for (char* c = cat; *c; ++c) *c = static_cast<char>(toupper(static_cast<unsigned char>(*c)));
                Caps(dl, {x0, top}, Fade(A1()), cat, 10.f);
            }
            const float nameSize = page ? 21.f : 17.f;
            const float nameY = top + (page ? 24.f : 16.f), nameH = TextSize(s_fontSemi, nameSize, "Ag").y;
            const float textW = w - kSwitchW - 12.f;
            TextEllipsis(dl, s_fontSemi, nameSize, {x0 - (page ? 1.f : 0.f), nameY}, Fade(kT1), m->name, textW);
            const char* desc = m->available ? m->description : "Not found in this game version";
            float y = nameY + nameH + 3.f;
            y += TextWrapped(dl, s_fontRegular, 12.f, {x0, y}, Fade(m->available ? kT3 : kDanger), desc, textW, 16.f, 3);
            if (m->warning) // amber tag: warning glyph + text
            {
                y += 6.f;
                const float h = 20.f;
                const ImVec2 ts = TextSize(s_fontMedium, 12.f, m->warning);
                const ImVec2 p = {x0, y}, q = {std::min(p.x + 28.f + ts.x + 10.f, x1), y + h};
                dl->AddRectFilled(p, q, Fade(WithAlpha(kAmber, 0.12f)), h * 0.5f);
                dl->AddRect(p, q, Fade(WithAlpha(kAmber, 0.35f)), h * 0.5f);
                IconText(dl, {p.x + 15.f, p.y + h * 0.5f}, 0xE7BA /* warning */, 11.f, Fade(kAmber));
                TextEllipsis(dl, s_fontMedium, 12.f, {p.x + 28.f, std::round(p.y + (h - ts.y) * 0.5f)}, Fade(kAmber), m->warning, q.x - p.x - 34.f);
                y += h;
            }
            {
                const ImVec2 sp = {x1 - kSwitchW, nameY + std::round((nameH - kSwitchH) * 0.5f)};
                ImGui::SetCursorScreenPos({sp.x - 6.f, sp.y - 6.f});
                static float hover = 0.f;
                if (ImGui::InvisibleButton("##inspectorswitch", {kSwitchW + 12.f, kSwitchH + 12.f}) && m->available) ToggleModule(*m);
                hover = Approach(hover, ImGui::IsItemHovered() ? 1.f : 0.f, 9.f);
                const float sa = ImGui::GetStyle().Alpha;
                if (!m->available) ImGui::GetStyle().Alpha *= 0.4f;
                Switch(dl, sp, EaseOutCubic(m->switchAnim), false, hover);
                ImGui::GetStyle().Alpha = sa;
            }

            // Footer: keybind + reset.
            const float fh = 32.f, fy = b.y - 18.f - fh, half = std::floor((w - 8.f) * 0.5f);
            {
                const bool capturing = State::bindingKey && s_bindTarget == &m->key;
                char key[48];
                if (capturing) snprintf(key, sizeof key, "Press a key\xE2\x80\xA6");
                else if (m->key) KeyName(m->key, key, sizeof key);
                else snprintf(key, sizeof key, "None");
                if (GhostButton("##keybind", m->holdKey ? "Hold key" : "Keybind", {x0, fy}, {half, fh}, 0, capturing, key) && !State::bindingKey && m->available)
                {
                    s_bindTarget = &m->key;
                    State::bindingKey = true;
                }
                const bool canReset = !m->settings.empty();
                const float sa = ImGui::GetStyle().Alpha;
                if (!canReset) ImGui::GetStyle().Alpha *= 0.45f;
                if (GhostButton("##reset", "Reset to default", {x0 + half + 8.f, fy}, {w - half - 8.f, fh}) && canReset)
                {
                    m->ResetSettings();
                    s_picker = nullptr;
                    NotifyInfo(m->name, "Settings reset to default", 0xE895, 2.f);
                }
                ImGui::GetStyle().Alpha = sa;
                const char* conflict = capturing ? nullptr : KeyConflictText(&m->key, m->key);
                if (capturing || conflict)
                {
                    const char* tip = capturing ? "Esc cancels  \xC2\xB7  Backspace clears" : conflict;
                    const ImVec2 ts = TextSize(s_fontRegular, 12.f, tip);
                    const float iw = conflict ? 17.f : 0.f, tx = std::round(x0 + (w - ts.x - iw) * 0.5f);
                    if (conflict) IconText(dl, {tx + 6.f, fy - 20.f + ts.y * 0.5f}, 0xE7BA /* warning */, 10.f, Fade(kAmber));
                    dl->AddText(s_fontRegular, 12.f, {tx + iw, fy - 20.f}, Fade(conflict ? kAmber : kT3), tip);
                }
            }

            // Scrolling body: preview, then the settings.
            const bool footerTip = (State::bindingKey && s_bindTarget == &m->key) || KeyConflict(&m->key, m->key);
            const float by0 = y + 16.f, by1 = fy - (footerTip ? 28.f : 12.f);
            const float mx = 10.f, my = 8.f; // room for row hover backgrounds
            ImGui::SetCursorScreenPos({x0 - mx, by0 - my});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {mx, my});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8.f, 12.f});
            ImGui::BeginChild("##inspector", {w + mx * 2.f, by1 - by0 + my * 2.f}, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
            Track(ImGui::GetWindowDrawList());
            if (s_debugScroll >= 0.f) ImGui::SetScrollY(s_debugScroll), s_debugScroll = -1.f; // clawz.page "scroll:<px>"
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (1.f - e) * 10.f);
            ImGui::PushFont(s_fontRegular, 12.f); // modules' own text (OnSettingsPage) at the inspector's size
            const float cw = ImGui::GetContentRegionAvail().x;
            ImGui::PushID(m->name);
            if (m->HasPreview() && !page) PreviewBlock(*m, cw);
            const float before = ImGui::GetCursorPosY();
            ModuleSettings(*m, cw);
            if (ImGui::GetCursorPosY() == before && (!m->HasPreview() || page))
            {
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                const ImVec2 p = ImGui::GetCursorScreenPos();
                cdl->AddRectFilled(p, {p.x + cw, p.y + 52.f}, Fade(kS2), 11.f);
                cdl->AddRect(p, {p.x + cw, p.y + 52.f}, Fade(kLine), 11.f);
                IconText(cdl, {p.x + 24.f, p.y + 26.f}, kIconCheck, 13.f, Fade(A1()));
                cdl->AddText(s_fontMedium, 12.f, {p.x + 42.f, p.y + 10.f}, Fade(kT1), "Nothing to set up");
                cdl->AddText(s_fontRegular, 11.f, {p.x + 42.f, p.y + 27.f}, Fade(kT3), "Turn it on and it just works");
                ImGui::Dummy({cw, 52.f});
            }
            ImGui::PopID();
            ImGui::PopFont();
            ImGui::Dummy({0, 2});
            const bool scrolled = ImGui::GetScrollY() > 1.f;
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            if (scrolled) dl->AddLine({x0, by0 - my}, {x1, by0 - my}, Fade(kLine));
            ImGui::PopStyleVar();
        }

        // Classic layout: live preview card beside the panel while a module page with a preview is open
        // (its own ImGui window; slides out from the panel edge, on the left when the right has no room).
        void PreviewDock(ImVec2 wp, ImVec2 size, ImVec2 center, float uiScale, float alpha)
        {
            static Module* shown = nullptr; // kept while the dock fades out
            Module* want = s_moduleWindow && s_editing && s_editing->HasPreview() ? s_editing : nullptr;
            if (want) shown = want;
            s_moduleWindowT = Approach(s_moduleWindowT, want ? 1.f : 0.f, want ? 5.f : 8.f);
            if (s_moduleWindowT <= 0.f || !shown) return;
            Module* m = shown;
            const float e = EaseOutCubic(s_moduleWindowT);

            // Height = the preview block's height (box + option control), measured on the previous frame.
            static float contentH = 0.f;
            const float w = 268.f, pad = 14.f, boxH = 220.f, gap = 12.f, slide = (1.f - e) * 20.f;
            const float h = pad + std::max(contentH, boxH) + pad;
            ImGuiIO& io = ImGui::GetIO();
            auto shownX = [&](float x) { return center.x + (x - center.x) * uiScale; }; // on-screen x of a panel-space x
            const float overflow = shownX(wp.x + size.x + gap + w) - (io.DisplaySize.x - 8.f);
            const bool right = overflow <= 0.f || shownX(wp.x - gap - w) < 8.f;
            // Neither side has room (large menu size / small window): move the panel left so the dock fits
            // on the right, when panel + dock fit on screen at all.
            if (want && overflow > 0.f && shownX(wp.x - gap - w) < 8.f && shownX(wp.x) - overflow >= 8.f)
            {
                wp.x -= std::ceil(overflow);
                ImGui::SetWindowPos("##clawz", wp);
            }
            const ImVec2 p = right ? ImVec2{wp.x + size.x + gap - slide, wp.y} : ImVec2{wp.x - gap - w + slide, wp.y};
            const ImVec2 q = {p.x + w, p.y + h};

            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha * e);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {pad, pad});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8.f, 8.f});
            ImGui::SetNextWindowPos(p, ImGuiCond_Always);
            ImGui::SetNextWindowSize({w, h}, ImGuiCond_Always);
            ImGui::Begin("##clawzdock", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | (want ? 0 : ImGuiWindowFlags_NoInputs));
            ImDrawList* dl = ImGui::GetWindowDrawList();
            Track(dl);
            dl->PushClipRectFullScreen();
            OuterShadow(dl, p, q, 16.f, Fade(IM_COL32(0, 0, 0, 130)), 36.f, 12.f);
            dl->PopClipRect();
            dl->AddRectFilled(p, q, Fade(kS1), 16.f);
            dl->AddRect(p, q, Fade(kLine2), 16.f);
            dl->AddLine({p.x + 16.f, p.y + 1.f}, {q.x - 16.f, p.y + 1.f}, Fade(IM_COL32(255, 255, 255, 10)));
            ImGui::SetCursorScreenPos({p.x + pad, p.y + pad});
            ImGui::PushFont(s_fontRegular, 12.f);
            PreviewBlock(*m, w - pad * 2.f, boxH);
            contentH = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y - (p.y + pad);
            ImGui::PopFont();
            ImGui::End();
            ImGui::PopStyleVar(3);
        }

        // Settings / Configs: one page across the grid and inspector area.
        void WidePage(ImDrawList* dl, ImVec2 a, ImVec2 b, float alpha)
        {
            const bool configs = s_tab == kConfigsTab;
            const float pad = 22.f, x0 = a.x + pad, x1 = b.x - pad;
            const char* title = configs ? "Configs" : "Settings";
            const char* sub = configs ? "Save your setup, switch between setups and share them" : "Customize how " CLIENT_NAME " looks and behaves";
            const float titleH = TextSize(s_fontSemi, 21.f, "Ag").y;
            dl->AddText(s_fontSemi, 21.f, {x0 - 1.f, a.y + 18.f}, Fade(kT1), title);
            dl->AddText(s_fontRegular, 12.f, {x0, a.y + 18.f + titleH + 1.f}, Fade(kT3), sub);
            const float y0 = std::round(a.y + 18.f + titleH + 1.f + TextSize(s_fontRegular, 12.f, "Ag").y + 18.f);

            const float mx = 10.f, my = 8.f;
            ImGui::SetCursorScreenPos({x0 - mx, y0 - my});
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha * EaseOutCubic(s_tabT));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {mx, my});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {8.f, 10.f});
            ImGui::BeginChild("##page", {x1 - x0 + mx * 2.f, b.y - 18.f - y0 + my * 2.f}, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
            Track(ImGui::GetWindowDrawList());
            if (s_debugScroll >= 0.f) ImGui::SetScrollY(s_debugScroll), s_debugScroll = -1.f;
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (1.f - EaseOutCubic(s_tabT)) * 14.f);
            ImGui::PushFont(s_fontRegular, 12.f);
            const float avail = ImGui::GetContentRegionAvail().x;
            if (configs) ConfigsSection(avail);
            else SettingsPage(std::min(avail, 860.f));
            ImGui::PopFont();
            ImGui::EndChild();
            ImGui::PopStyleVar(3);
        }
    }

    void DrawPanel()
    {
        ImGuiIO& io = ImGui::GetIO();
        const float t = s_openT;
        // Menu size: laid out at the design size, then scaled around the panel centre (with the open
        // animation's scale); fonts are rasterized at the final size.
        const float uiScale = MenuScale();
        const float scale = uiScale * (0.965f + 0.035f * EaseOutCubic(t));
        const float alpha = EaseOutCubic(t);
        s_tabT = Approach(s_tabT, 1.f, 4.5f);
        s_lists.clear();

        // Panel size: the full design size when the window allows, smaller otherwise.
        const ImVec2 room = {io.DisplaySize.x / uiScale, io.DisplaySize.y / uiScale};
        const ImVec2 size = {std::clamp(room.x - 64.f, kPanelMin.x, kPanelMax.x), std::clamp(room.y - 64.f, kPanelMin.y, kPanelMax.y)};
        s_panelSize = size;

        const ImVec2 fbScale = ImGui::GetMainViewport()->FramebufferScale;
        SetFontDensity(uiScale);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        ImVec2 at = {(io.DisplaySize.x - size.x) * 0.5f, (io.DisplaySize.y - size.y) * 0.5f};
        // Keep the panel on screen: all of it after the game's size changed, enough to grab it again while dragging
        // (at low resolutions it fills most of the picture and could hardly be moved otherwise). Done before Begin (ImGui applies drags in NewFrame) so
        // the whole frame is laid out at the corrected position. Checked on the scaled (shown) rect.
        if (ImGuiWindow* existing = ImGui::FindWindowByName("##clawz"))
        {
            static ImVec2 fitted{};
            const bool resized = fitted.x != io.DisplaySize.x || fitted.y != io.DisplaySize.y;
            fitted = io.DisplaySize;
            const float margin = 8.f, grab = 200.f;
            // `low`: how far the shown rect may start left of / above the picture.
            auto fit = [&](float v, float s, float avail, float low) {
                const float shift = s * (1.f - uiScale) * 0.5f, rs = s * uiScale; // shown rect = v + shift, size rs
                float rv = v + shift;
                if (!resized) rv = std::clamp(rv, low, std::max(low, avail - grab));
                else rv = avail < rs + margin * 2 ? (avail - rs) * 0.5f : std::clamp(rv, margin, avail - rs - margin);
                return std::round(rv - shift);
            };
            ImVec2 c = {fit(existing->Pos.x, size.x, io.DisplaySize.x, grab - size.x * uiScale), fit(existing->Pos.y, size.y, io.DisplaySize.y, 0.f)};
            if (std::fabs(c.x - existing->Pos.x) > 0.5f || std::fabs(c.y - existing->Pos.y) > 0.5f) ImGui::SetNextWindowPos(c, ImGuiCond_Always);
            else c = existing->Pos;
            at = c;
        }
        else
            ImGui::SetNextWindowPos(at, ImGuiCond_Always);
        const LayoutArea area({at.x + size.x * 0.5f, at.y + size.y * 0.5f}, scale);
        ImGui::PushFont(s_fontRegular, 13.f);
        ImGui::Begin("##clawz", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        Track(dl);
        const ImVec2 wp = ImGui::GetWindowPos(), we = {wp.x + size.x, wp.y + size.y};
        const ImVec2 center = {wp.x + size.x * 0.5f, wp.y + size.y * 0.5f};
        const bool wide = s_tab == kSettingsTab || s_tab == kConfigsTab;
        const bool windowLayout = s_settingsLayout == 1;
        if (wide || !windowLayout) s_moduleWindow = false;
        State::menuCenterX = center.x;
        State::menuCenterY = center.y;
        if (wide) s_crosshairOpen = false;
        if (s_tab != kSettingsTab) s_keybindsOpen = s_visibilityOpen = false;
        State::escapeInMenu = (windowLayout && s_moduleWindow) || s_keybindsOpen || s_visibilityOpen || s_crosshairOpen;
        if (State::escapeInMenu && !State::bindingKey && !State::textInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) // typing: Esc only leaves the field
        {
            if (s_keybindsOpen || s_visibilityOpen || s_crosshairOpen) s_keybindsOpen = s_visibilityOpen = s_crosshairOpen = false;
            else s_moduleWindow = false, s_picker = nullptr;
        }

        // Panel body: glass over the blurred game. The shadow reaches past the window rect, so lift
        // the window's clipping for it.
        dl->PushClipRectFullScreen();
        OuterShadow(dl, wp, we, kRadius, Fade(IM_COL32(0, 0, 0, 140)), 50.f, 18.f);
        dl->PopClipRect();
        dl->AddRectFilled(wp, we, Fade(kS1), kRadius);
        dl->AddRectFilled(wp, {wp.x + kSidebarW, we.y}, Fade(IM_COL32(0, 0, 0, 46)), kRadius, ImDrawFlags_RoundCornersLeft);
        dl->AddLine({wp.x + kSidebarW, wp.y + 1.f}, {wp.x + kSidebarW, we.y - 1.f}, Fade(kLine));
        const float ix = windowLayout ? we.x : we.x - kInspectorW;
        if (!wide && !windowLayout)
        {
            dl->AddRectFilled({ix, wp.y}, we, Fade(IM_COL32(255, 255, 255, 3)), kRadius, ImDrawFlags_RoundCornersRight);
            dl->AddLine({ix, wp.y + 1.f}, {ix, we.y - 1.f}, Fade(kLine));
        }
        dl->AddRect(wp, we, Fade(kLine2), kRadius);
        dl->AddLine({wp.x + kRadius, wp.y + 1.f}, {we.x - kRadius, wp.y + 1.f}, Fade(IM_COL32(255, 255, 255, 10))); // top highlight

        Sidebar(dl, wp, size);

        if (wide) WidePage(dl, {wp.x + kSidebarW, wp.y}, we, alpha);
        else
        {
            // Which modules are visible (the "Enabled" filter keeps the selected one).
            std::vector<Module*> list;
            const bool searching = s_search[0] != 0;
            for (Module* m : Modules::All())
            {
                const bool match = searching ? ContainsNoCase(m->name, s_search) || ContainsNoCase(m->description, s_search)
                                   : s_tab == kPinnedTab ? m->pinned
                                                         : static_cast<int>(m->category) == s_tab;
                if (match && !m->internal && (!s_onlyEnabled || m->enabled || m == s_editing)) list.push_back(m);
            }
            if (!list.empty() && !InList(list, s_editing)) s_editing = list.front();
            else if (list.empty() && !searching) s_editing = nullptr;

            if (windowLayout && s_moduleWindow && s_editing) Inspector(dl, {wp.x + kSidebarW, wp.y}, we, alpha, true);
            else Grid(dl, {wp.x + kSidebarW, wp.y}, {ix, we.y}, list, searching, alpha);
            if (!windowLayout) Inspector(dl, {ix, wp.y}, we, alpha);
        }

        ImGui::End();
        if (windowLayout) PreviewDock(wp, size, center, uiScale, alpha);
        KeybindsWindow(wp, size, alpha);
#if CLAWZ_HUD_PLACES
        HudVisibilityWindow(wp, size, alpha);
#endif
#if CLAWZ_CROSSHAIR_EDITOR
        CrosshairEditorWindow(wp, size, alpha);
#endif
        ImGui::PopFont();
        ImGui::PopStyleVar();

        ScaleTracked(center, scale);
        s_panelClip = dl->CmdBuffer.empty() ? ImVec4{} : dl->CmdBuffer[0].ClipRect;
        SetFontDensity(fbScale.x);
    }
}
