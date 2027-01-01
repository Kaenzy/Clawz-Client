// Menu building blocks: module cards, settings rows (switch, key, slider, choice), buttons.
#include "ui.h"

namespace Ui
{
    namespace
    {
        constexpr float kLabelSize = 12.5f, kDescSize = 11.5f, kDescLine = 15.f, kLabelH = 17.f;

        // Faint highlight behind a hovered flat row (reaches a little past the row, rows are flush).
        void RowHover(ImDrawList* dl, ImVec2 p, ImVec2 q, float hover)
        {
            if (hover > 0.f) dl->AddRectFilled({p.x - 8.f, p.y - 5.f}, {q.x + 8.f, q.y + 5.f}, Fade(WithAlpha(IM_COL32(255, 255, 255, 9), hover)), 8.f);
        }

        float Clamp01(float v) { return std::clamp(v, 0.f, 1.f); }

        // Slider track with fill (from zero for ranges around it) and the white knob with its soft ring.
        void Track(ImDrawList* dl, float x0, float x1, float cy, float t, float zeroT, float hover, bool active)
        {
            const float fx = x0 + (x1 - x0) * t, zx = x0 + (x1 - x0) * zeroT;
            dl->AddRectFilled({x0, cy - 2.f}, {x1, cy + 2.f}, Fade(kOff), 2.f);
            if (std::fabs(fx - zx) > 0.5f) dl->AddRectFilled({std::min(zx, fx), cy - 2.f}, {std::max(zx, fx), cy + 2.f}, Fade(A1()), 2.f);
            if (zeroT > 0.f) dl->AddRectFilled({zx - 1.f, cy - 5.f}, {zx + 1.f, cy + 5.f}, Fade(IM_COL32(255, 255, 255, 50)), 1.f);
            const float ring = 10.f + (active ? 1.5f : hover);
            dl->AddCircleFilled({fx, cy}, ring, Fade(A1(active ? 0.28f : 0.13f + 0.07f * hover)), 32);
            dl->AddCircleFilled({fx, cy + 1.f}, 7.f, Fade(IM_COL32(0, 0, 0, 110)), 24);
            dl->AddCircleFilled({fx, cy}, 6.5f, Fade(IM_COL32_WHITE), 24);
        }

        // Drag on [x0, x1] sets the value (whole-number formats snap).
        void DragValue(Setting& s, float x0, float x1, bool active)
        {
            if (!active) return;
            const float t = Clamp01((ImGui::GetIO().MousePos.x - x0) / (x1 - x0));
            s.value = s.min + (s.max - s.min) * t;
            if (strstr(s.format, "%.0f")) s.value = std::round(s.value);
        }

        float ZeroT(const Setting& s) { return s.min < 0.f && s.max > 0.f ? -s.min / (s.max - s.min) : 0.f; }
    }

    // One physical click sometimes reaches ImGui twice (down/up/down/up ~50 ms apart: duplicated pointer
    // events or a chattering switch), which turned a module on and straight off again. Nobody flips the
    // same switch twice within 300 ms on purpose, so the second flip is ignored.
    bool FlipAllowed([[maybe_unused]] const void* what)
    {
#if CLAWZ_DUPLICATE_CLICKS
        static const void* last = nullptr;
        static double lastTime = -1.0;
        const double now = ImGui::GetTime();
        if (last == what && now - lastTime < 0.3) return false;
        last = what;
        lastTime = now;
#endif
        return true;
    }

    void ToggleModule(Module& m)
    {
        if (!FlipAllowed(&m)) return;
        Modules::SetEnabled(m, !m.enabled);
        Notify(m.name, m.enabled);
    }

    void ModuleCard(Module& m, float w, float h)
    {
        ImGuiIO& io = ImGui::GetIO();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos(), q = {p.x + w, p.y + h};
        const float mid = p.y + h * 0.5f;
        const ImVec2 swP = {q.x - 12.f - kSwitchW, mid - kSwitchH * 0.5f}, swQ = {swP.x + kSwitchW, swP.y + kSwitchH};

        ImGui::PushID(m.name);
        const bool clicked = ImGui::InvisibleButton("##card", {w, h});
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool overSwitch = hovered && ImGui::IsMouseHoveringRect({swP.x - 8.f, swP.y - 8.f}, {swQ.x + 8.f, swQ.y + 8.f});
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle) && m.available)
        {
            m.pinned = !m.pinned;
            NotifyInfo(m.name, m.pinned ? "Pinned" : "Removed from Pinned", m.pinned ? kIconPinned : kIconPin, 1.6f);
        }
        // Side panel: click selects, double-click toggles. Classic layout: click opens the module's page.
        const bool window = s_settingsLayout == 1;
        const bool toggle = m.available && ((clicked && overSwitch) || (!window && hovered && !overSwitch && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)));
        const bool open = clicked || (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right));
        if (toggle) ToggleModule(m);
        else if (open && window)
        {
            if (s_editing != &m) s_inspectT = 0.f;
            s_editing = &m;
            s_moduleWindow = true;
            s_moduleWindowT = 0.f;
        }
        else if (open && s_editing != &m)
        {
            s_editing = &m;
            s_inspectT = 0.f;
        }

        const bool selected = s_editing == &m && (!window || s_moduleWindow);
        m.hoverAnim = Approach(m.hoverAnim, hovered ? 1.f : 0.f, 8.f);
        m.gearAnim = Approach(m.gearAnim, selected ? 1.f : 0.f, 7.f); // selection
        m.pinAnim = Approach(m.pinAnim, overSwitch ? 1.f : 0.f, 10.f);
        const float hv = EaseOutCubic(m.hoverAnim), sel = EaseOutCubic(m.gearAnim), sw = EaseOutCubic(m.switchAnim);

        // Surface: selected = lighter with an accent ring and a soft outer glow.
        if (sel > 0.f) dl->AddRect({p.x - 1.5f, p.y - 1.5f}, {q.x + 1.5f, q.y + 1.5f}, Fade(A1(0.13f * sel)), 13.5f, 0, 3.f);
        dl->AddRectFilled(p, q, Fade(Mix(Mix(kS2, kS3, hv * 0.5f), kS3, sel)), 12.f);
        dl->AddRect(p, q, Fade(Mix(Mix(kLine, kLine2, hv), A1(0.6f), sel)), 12.f);

        // Icon tile: accent while the module is on.
        const float tile = 32.f;
        const ImVec2 tp = {p.x + 12.f, mid - tile * 0.5f}, tq = {tp.x + tile, tp.y + tile};
        dl->AddRectFilled(tp, tq, Fade(Mix(kS4, A1(0.13f), sw)), 9.f);
        IconText(dl, {tp.x + tile * 0.5f, tp.y + tile * 0.5f}, m.icon ? m.icon : kCategoryIcons[static_cast<int>(m.category)], 14.f, Fade(Mix(kT3, A1(), sw)));

        // Name + key chip, description below.
        const float tx = tq.x + 11.f, textR = swP.x - 10.f;
        const float nameH = TextSize(s_fontSemi, 13.5f, "Ag").y, descH = TextSize(s_fontRegular, 11.5f, "Ag").y;
        const float top = std::round(mid - (nameH + 2.f + descH) * 0.5f);
        char key[40] = "";
        if (m.key) KeyName(m.key, key, sizeof key);
        const ImVec2 ks = m.key ? KbdSize(key, 10.f) : ImVec2{};
        const float nameMax = std::max(0.f, textR - tx - (m.key ? ks.x + 8.f : 0.f) - (m.pinned ? 16.f : 0.f));
        TextEllipsis(dl, s_fontSemi, 13.5f, {tx, top}, Fade(m.available ? kT1 : kT3), m.name, nameMax);
        float cx = tx + std::min(TextSize(s_fontSemi, 13.5f, m.name).x, nameMax) + 8.f;
        if (m.key)
        {
            // Key chip centred on the name's capital height.
            float capMid = top + nameH * 0.5f;
            if (const ImFontGlyph* g = s_fontSemi->GetFontBaked(13.5f)->FindGlyph('H')) capMid = top + (g->Y0 + g->Y1) * 0.5f;
            Kbd(dl, {cx, std::round(capMid - ks.y * 0.5f)}, key, Fade(kT2), 10.f);
            cx += ks.x + 6.f;
        }
        if (m.pinned) IconText(dl, {cx + 5.f, top + nameH * 0.5f}, kIconPinned, 10.f, Fade(A1()));
        TextEllipsis(dl, s_fontRegular, 11.5f, {tx, top + nameH + 2.f}, Fade(m.available ? kT3 : kDanger),
                     m.available ? m.description : "Not found in this game version", textR - tx);

        const float a = ImGui::GetStyle().Alpha;
        if (!m.available) ImGui::GetStyle().Alpha *= 0.4f;
        Switch(dl, swP, sw, false, EaseOutCubic(m.pinAnim));
        ImGui::GetStyle().Alpha = a;
    }

    void ModuleGrid(const std::vector<Module*>& list, float width)
    {
        const int cols = width >= 780.f ? 3 : width >= 460.f ? 2 : 1;
        const float cw = std::floor((width - kGridGap * (cols - 1)) / cols);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        for (size_t i = 0; i < list.size(); ++i)
        {
            const int col = static_cast<int>(i % cols), row = static_cast<int>(i / cols);
            ImGui::SetCursorScreenPos({origin.x + col * (cw + kGridGap), origin.y + row * (kCardH + kGridGap)});
            ModuleCard(*list[i], col == cols - 1 ? width - col * (cw + kGridGap) : cw, kCardH);
        }
        const int rows = static_cast<int>((list.size() + cols - 1) / cols);
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy({width, rows * kCardH + std::max(rows - 1, 0) * kGridGap + 4.f});
    }

    void EmptyState(const char* title, const char* sub, float width, unsigned icon)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float cx = p.x + width * 0.5f, y = p.y + 60.f, s = 56.f;
        const float bob = std::sin(s_time * 2.f) * 3.f;
        const ImVec2 tp = {cx - s * 0.5f, y + bob};
        dl->AddRectFilled(tp, {tp.x + s, tp.y + s}, Fade(A1(0.13f)), 16.f);
        IconText(dl, {cx, tp.y + s * 0.5f}, icon ? icon : s_tab == kPinnedTab ? kIconPin : kCategoryIcons[std::min(s_tab, kSettingsTab - 1)], 24.f, Fade(A1()));
        const ImVec2 ts = TextSize(s_fontSemi, 15.f, title);
        dl->AddText(s_fontSemi, 15.f, {std::round(cx - ts.x * 0.5f), y + s + 22.f}, Fade(kT1), title);
        const ImVec2 ss = TextSize(s_fontRegular, 13.f, sub);
        dl->AddText(s_fontRegular, 13.f, {std::round(cx - ss.x * 0.5f), y + s + 46.f}, Fade(kT3), sub);
        ImGui::Dummy({width, 220.f});
    }

    Row BeginRow(const char* id, float width, float& hover, float height, bool interactive, bool card)
    {
        Row r;
        r.dl = ImGui::GetWindowDrawList();
        r.p = ImGui::GetCursorScreenPos();
        r.q = {r.p.x + width, r.p.y + height};
        r.mid = r.p.y + height * 0.5f;
        ImGui::PushID(id);
        if (interactive)
        {
            r.clicked = ImGui::InvisibleButton("##row", {width, height});
            r.hovered = ImGui::IsItemHovered();
        }
        else
        {
            ImGui::Dummy({width, height});
            r.clicked = false;
            r.hovered = ImGui::IsMouseHoveringRect(r.p, r.q) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        }
        ImGui::PopID();
        hover = Approach(hover, r.hovered ? 1.f : 0.f, 8.f);
        if (card)
        {
            r.dl->AddRectFilled(r.p, r.q, Fade(Mix(kS2, kS3, hover)), 12.f);
            r.dl->AddRect(r.p, r.q, Fade(Mix(kLine, kLine2, hover)), 12.f);
        }
        else if (interactive) RowHover(r.dl, r.p, r.q, hover);
        return r;
    }

    // Title (+ optional one-line description) centred vertically on `centerY`, from r.p.x, clipped
    // before `rightLimit`.
    void RowText(const Row& r, const char* title, const char* desc, float rightLimit, float centerY)
    {
        const float titleH = TextSize(s_fontMedium, kLabelSize, "Ag").y, descH = TextSize(s_fontRegular, kDescSize, "Ag").y;
        const float textW = rightLimit - r.p.x;
        if (!desc || !*desc)
        {
            TextEllipsis(r.dl, s_fontMedium, kLabelSize, {r.p.x, std::round(centerY - titleH * 0.5f)}, Fade(kT1), title, textW);
            return;
        }
        const float top = std::round(centerY - (titleH + 3.f + descH) * 0.5f);
        TextEllipsis(r.dl, s_fontMedium, kLabelSize, {r.p.x, top}, Fade(kT1), title, textW);
        TextEllipsis(r.dl, s_fontRegular, kDescSize, {r.p.x, top + titleH + 3.f}, Fade(kT3), desc, textW);
    }

    // Label + wrapped description on the left, a control `controlW` wide on the right.
    namespace
    {
        struct LabeledRow
        {
            Row r;
            float textW;
        };
        LabeledRow BeginLabeled(const char* id, const char* title, const char* desc, float controlW, float& hover, float width, bool interactive,
                                ImU32 descCol = 0)
        {
            const float textW = width - controlW - 16.f;
            const float descH = WrappedHeight(s_fontRegular, kDescSize, desc, textW, kDescLine, 3);
            const float h = std::max(kSmallSwitchH, kLabelH + (descH > 0.f ? 2.f + descH : 0.f));
            LabeledRow l{BeginRow(id, width, hover, h, interactive), textW};
            const float top = descH > 0.f ? l.r.p.y : std::round(l.r.mid - kLabelH * 0.5f);
            const float off = std::round((kLabelH - TextSize(s_fontMedium, kLabelSize, "Ag").y) * 0.5f);
            TextEllipsis(l.r.dl, s_fontMedium, kLabelSize, {l.r.p.x, top + off}, Fade(kT1), title, textW);
            if (descH > 0.f)
                TextWrapped(l.r.dl, s_fontRegular, kDescSize, {l.r.p.x, top + kLabelH + 2.f}, Fade(descCol ? descCol : kT3), desc, textW, kDescLine, 3);
            return l;
        }
    }

    bool SwitchRow(const char* id, const char* title, const char* desc, bool value, float& sw, float& hover, float width)
    {
        LabeledRow l = BeginLabeled(id, title, desc, kSmallSwitchW, hover, width, true);
        sw = Approach(sw, value ? 1.f : 0.f, 6.f);
        Switch(l.r.dl, {l.r.q.x - kSmallSwitchW, std::round(l.r.mid - kSmallSwitchH * 0.5f)}, EaseOutCubic(sw), true, hover);
        return l.r.clicked;
    }

    void SettingRow(int idx, const char* title, const char* desc, bool& value, float width)
    {
        char id[16];
        snprintf(id, sizeof id, "set%d", idx);
        RowAnim& s = s_rowAnim[idx];
        if (SwitchRow(id, title, desc, value, s.sw, s.hover, width) && FlipAllowed(&value)) value = !value;
    }

    // Key binding row: the bound key as a chip on the right; click to capture the next key.
    void KeyRow(const char* id, const char* title, const char* desc, int& key, float& hover, float width, const char* warning)
    {
        const bool capturing = State::bindingKey && s_bindTarget == &key;
        char name[48];
        if (capturing) snprintf(name, sizeof name, "Press a key\xE2\x80\xA6");
        else if (key) KeyName(key, name, sizeof name);
        else snprintf(name, sizeof name, "None");
        const ImVec2 ks = KbdSize(name, 11.f);
        const float cw = std::max(ks.x + 6.f, 54.f), ch = 22.f;
        const bool warn = warning && !capturing;
        LabeledRow l = BeginLabeled(id, title, capturing ? "Esc cancels  \xC2\xB7  Backspace clears" : warn ? warning : desc, cw, hover, width, true,
                                    warn ? kAmber : 0);
        if (l.r.clicked && !State::bindingKey)
        {
            s_bindTarget = &key;
            State::bindingKey = true;
        }
        const ImVec2 cp = {l.r.q.x - cw, std::round(l.r.mid - ch * 0.5f)}, cq = {l.r.q.x, cp.y + ch};
        l.r.dl->AddRectFilled(cp, cq, Fade(capturing ? A1(0.13f) : Mix(kS2, kS3, hover)), 6.f);
        l.r.dl->AddRect(cp, cq, Fade(capturing ? A1(0.6f) : warn ? WithAlpha(kAmber, 0.6f) : kLine2), 6.f);
        const ImVec2 ts = TextSize(s_fontMono, 11.f, name);
        l.r.dl->AddText(s_fontMono, 11.f, {std::round(cp.x + (cw - ts.x) * 0.5f), std::round(cp.y + (ch - ts.y) * 0.5f)},
                        Fade(capturing ? A1() : warn ? kAmber : key ? kT1 : kT3), name);
    }

    void SliderRow(Setting& s, float width)
    {
        const char* desc = s.Description();
        const float descH = WrappedHeight(s_fontRegular, kDescSize, desc, width, kDescLine, 3);
        const float headH = kLabelH + (descH > 0.f ? 2.f + descH : 0.f), h = headH + 6.f + 16.f;
        Row r = BeginRow(s.name, width, s.hover, h, false);
        const ImVec2 after = ImGui::GetCursorScreenPos(); // layout position after the row
        char value[32];
        snprintf(value, sizeof value, s.format, s.value);
        const ImVec2 vs = TextSize(s_fontMono, 11.f, value);
        const float off = std::round((kLabelH - TextSize(s_fontMedium, kLabelSize, "Ag").y) * 0.5f);
        r.dl->AddText(s_fontMono, 11.f, {r.q.x - vs.x, r.p.y + std::round((kLabelH - vs.y) * 0.5f)}, Fade(kT2), value);
        TextEllipsis(r.dl, s_fontMedium, kLabelSize, {r.p.x, r.p.y + off}, Fade(kT1), s.Title(), width - vs.x - 16.f);
        if (descH > 0.f) TextWrapped(r.dl, s_fontRegular, kDescSize, {r.p.x, r.p.y + kLabelH + 2.f}, Fade(kT3), desc, width, kDescLine, 3);

        const float cy = r.p.y + headH + 6.f + 8.f, x0 = r.p.x + 7.f, x1 = r.q.x - 7.f;
        ImGui::SetCursorScreenPos({r.p.x, cy - 12.f});
        ImGui::PushID(s.name);
        ImGui::InvisibleButton("##track", {width, 24.f});
        const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        DragValue(s, x0, x1, active);
        ImGui::SetCursorScreenPos(after); // continue layout below the row, not below the track button
        s.anim = Approach(s.anim, hovered || active ? 1.f : 0.f, 8.f);
        Track(r.dl, x0, x1, cy, Clamp01((s.value - s.min) / (s.max - s.min)), ZeroT(s), s.anim, active);
    }

    int Segmented(const char* id, const std::vector<const char*>& items, int selected, float width, float height)
    {
        const int n = static_cast<int>(items.size());
        if (n == 0) return -1;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float pad = 3.f, gap = 2.f;
        // Columns per line: as many as fit their widest label.
        float widest = 0.f;
        for (const char* c : items) widest = std::max(widest, TextSize(s_fontMedium, 12.f, c).x);
        int perLine = n;
        while (perLine > 1 && (width - pad * 2 - gap * (perLine - 1)) / perLine < widest + 14.f) --perLine;
        const int lines = (n + perLine - 1) / perLine;
        perLine = (n + lines - 1) / lines; // balance the lines (5 = 3 + 2, not 4 + 1)
        const float h = pad * 2 + height * lines + gap * (lines - 1);
        const ImVec2 q = {p.x + width, p.y + h};
        dl->AddRectFilled(p, q, Fade(kS2), 9.f);
        dl->AddRect(p, q, Fade(kLine), 9.f);

        ImGui::PushID(id);
        // Selection highlight slides between segments on a single line.
        ImGuiStorage* store = ImGui::GetStateStorage();
        const ImGuiID key = ImGui::GetID("##slide");
        int result = -1;
        for (int i = 0; i < n; ++i)
        {
            const int line = i / perLine, col = i % perLine;
            const int inLine = std::min(perLine, n - line * perLine);
            const float segW = (width - pad * 2 - gap * (inLine - 1)) / inLine;
            const ImVec2 a = {p.x + pad + col * (segW + gap), p.y + pad + line * (height + gap)}, b = {a.x + segW, a.y + height};
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##seg", {segW, height})) result = i;
            const bool over = ImGui::IsItemHovered();
            ImGui::PopID();
            const bool sel = i == selected;
            if (sel)
            {
                // Kept relative to the control, so moving the panel doesn't drag the highlight behind.
                const float target = a.x - p.x;
                float& x = *store->GetFloatRef(key, target);
                if (lines == 1 && std::fabs(x - target) < width) x = Damp(x, target, 18.f);
                else x = target;
                const float sx = std::round(p.x + x);
                dl->AddRectFilled({sx, a.y}, {sx + segW, b.y}, Fade(A1()), 6.5f);
            }
            else if (over) dl->AddRectFilled(a, b, Fade(IM_COL32(255, 255, 255, 12)), 6.5f);
        }
        // Labels on top (the sliding highlight may pass under neighbours).
        for (int i = 0; i < n; ++i)
        {
            const int line = i / perLine, col = i % perLine;
            const int inLine = std::min(perLine, n - line * perLine);
            const float segW = (width - pad * 2 - gap * (inLine - 1)) / inLine;
            const ImVec2 a = {p.x + pad + col * (segW + gap), p.y + pad + line * (height + gap)};
            const ImVec2 ts = TextSize(s_fontMedium, 12.f, items[i]);
            const bool sel = i == selected;
            const bool over = ImGui::IsMouseHoveringRect(a, {a.x + segW, a.y + height});
            TextEllipsis(dl, s_fontMedium, 12.f, {std::round(a.x + std::max((segW - ts.x) * 0.5f, 6.f)), std::round(a.y + (height - ts.y) * 0.5f)},
                         Fade(sel ? Ink() : over ? kT1 : kT2), items[i], segW - 12.f);
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy({width, h});
        return result;
    }

    void ChoiceRow(Setting& s, float width)
    {
        const int hit = ChoiceLine(s.name, s.Title(), s.Description(), s.choices, s.choice, width);
        if (hit >= 0) s.choice = hit;
    }

    int ChoiceLine(const char* id, const char* label, const char* desc, const std::vector<const char*>& items, int selected, float width)
    {
        // Label, the segmented control across the row, the selected choice's description below.
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float off = std::round((kLabelH - TextSize(s_fontMedium, kLabelSize, "Ag").y) * 0.5f);
        TextEllipsis(dl, s_fontMedium, kLabelSize, {p.x, p.y + off}, Fade(kT1), label, width);
        ImGui::Dummy({width, kLabelH});
        ImGui::SetCursorScreenPos({p.x, p.y + kLabelH + 6.f});
        const int hit = Segmented(id, items, selected, width);
        if (desc && *desc)
        {
            const ImVec2 dp = {p.x, ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y + 6.f};
            const float dh = TextWrapped(dl, s_fontRegular, kDescSize, dp, Fade(kT3), desc, width, kDescLine, 3);
            ImGui::SetCursorScreenPos(dp);
            ImGui::Dummy({width, dh});
        }
        return hit;
    }

    int ChoiceInline(const char* id, const char* label, const std::vector<const char*>& items, int selected, float indent, float width, float choicesW)
    {
        constexpr float h = 30.f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float th = TextSize(s_fontMedium, 12.5f, "Ag").y;
        TextEllipsis(ImGui::GetWindowDrawList(), s_fontMedium, 12.5f, {p.x + indent, std::round(p.y + (h - th) * 0.5f)}, Fade(indent > 0.f ? kT2 : kT1), label,
                     width - indent - choicesW - 12.f);
        ImGui::SetCursorScreenPos({p.x + width - choicesW, p.y});
        const int hit = Segmented(id, items, selected, choicesW, 24.f);
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy({width, h});
        return hit;
    }

    // Several sliders of one group in a single card: "label  [-----o-----]  value" per line.
    void SliderGroupCard(Setting* const* items, int count, float width)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float padY = 4.f, lineH = 32.f, pad = 12.f;
        float labelW = 0.f, valueW = 0.f;
        for (int i = 0; i < count; ++i)
        {
            const Setting& s = *items[i];
            labelW = std::max(labelW, TextSize(s_fontMedium, kLabelSize, s.label ? s.label : s.name).x);
            char value[32];
            snprintf(value, sizeof value, s.format, s.value);
            valueW = std::max(valueW, TextSize(s_fontMono, 11.f, value).x);
        }
        labelW = std::min(labelW + 14.f, width * 0.35f);
        valueW = std::max(valueW + 12.f, 44.f);
        const float h = padY * 2.f + lineH * count;
        const ImVec2 q = {p.x + width, p.y + h};
        dl->AddRectFilled(p, q, Fade(kS2), 10.f);
        dl->AddRect(p, q, Fade(kLine), 10.f);
        for (int i = 0; i < count; ++i)
        {
            Setting& s = *items[i];
            const float cy = std::round(p.y + padY + lineH * (i + 0.5f));
            if (i) dl->AddLine({p.x + pad, cy - lineH * 0.5f}, {q.x - pad, cy - lineH * 0.5f}, Fade(IM_COL32(255, 255, 255, 8)));
            const char* label = s.label ? s.label : s.name;
            const ImVec2 ls = TextSize(s_fontMedium, kLabelSize, label);
            TextEllipsis(dl, s_fontMedium, kLabelSize, {p.x + pad, std::round(cy - ls.y * 0.5f)}, Fade(kT1), label, labelW - 8.f);
            char value[32];
            snprintf(value, sizeof value, s.format, s.value);
            const ImVec2 vs = TextSize(s_fontMono, 11.f, value);
            dl->AddText(s_fontMono, 11.f, {q.x - pad - vs.x, std::round(cy - vs.y * 0.5f)}, Fade(kT2), value);

            const float x0 = p.x + pad + labelW + 8.f, x1 = q.x - pad - valueW - 8.f;
            ImGui::SetCursorScreenPos({x0 - 10.f, cy - 12.f});
            ImGui::PushID(s.name);
            ImGui::InvisibleButton("##track", {x1 - x0 + 20.f, 24.f});
            const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            DragValue(s, x0, x1, active);
            s.anim = Approach(s.anim, hovered || active ? 1.f : 0.f, 8.f);
            Track(dl, x0, x1, cy, Clamp01((s.value - s.min) / (s.max - s.min)), ZeroT(s), s.anim, active);
        }
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy({width, h});
    }

    void SectionLabel(const char* text)
    {
        // A little extra space above (none at the top of a page), close to its rows below.
        if (ImGui::GetCursorPosY() > ImGui::GetStyle().WindowPadding.y + 20.f) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6.f);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        Caps(ImGui::GetWindowDrawList(), {p.x, p.y + 2.f}, Fade(kT3), text, 10.f, 1.3f);
        ImGui::Dummy({0, 12.f});
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + 8.f);
    }

    bool GhostButton(const char* id, const char* label, ImVec2 p, ImVec2 size, unsigned icon, bool accent, const char* kbd)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImGui::SetCursorScreenPos(p);
        const bool clicked = ImGui::InvisibleButton(id, size);
        const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
        float& hover = *ImGui::GetStateStorage()->GetFloatRef(ImGui::GetItemID(), 0.f);
        hover = Approach(hover, hovered ? 1.f : 0.f, 9.f);
        const ImVec2 q = {p.x + size.x, p.y + size.y};
        dl->AddRectFilled(p, q, Fade(accent ? A1(0.13f + 0.07f * hover) : Mix(kS2, kS4, held ? 1.f : hover)), 9.f);
        dl->AddRect(p, q, Fade(accent ? A1(0.6f) : Mix(kLine, kLine2, hover)), 9.f);
        const ImVec2 ls = TextSize(s_fontMedium, 12.f, label);
        const float gw = icon ? 14.f + 8.f : 0.f;
        const ImVec2 ks = kbd ? KbdSize(kbd, 10.f) : ImVec2{};
        const float total = gw + ls.x + (kbd ? 8.f + ks.x : 0.f);
        float x = std::round(p.x + (size.x - total) * 0.5f);
        const float cy = p.y + size.y * 0.5f;
        if (icon) IconText(dl, {x + 7.f, cy}, icon, 12.f, Fade(accent ? A1() : Mix(kT2, kT1, hover)));
        x += gw;
        dl->AddText(s_fontMedium, 12.f, {x, std::round(cy - ls.y * 0.5f)}, Fade(accent ? A1() : kT1), label);
        if (kbd) Kbd(dl, {x + ls.x + 8.f, std::round(cy - ks.y * 0.5f)}, kbd, Fade(kT2), 10.f);
        return clicked;
    }

    bool WideButton(const char* id, const char* label, unsigned icon, float width, ImU32 c0, ImU32, bool filled)
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = 34.f;
        if (!filled)
        {
            const bool clicked = GhostButton(id, label, p, {width, h}, icon);
            ImGui::SetCursorScreenPos(p);
            ImGui::Dummy({width, h});
            return clicked;
        }
        // Filled: the accent (ink text) or a strong color like the red Unload (white text).
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool clicked = ImGui::InvisibleButton(id, {width, h});
        const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
        const ImVec2 q = {p.x + width, p.y + h};
        const bool accent = c0 == A1();
        const ImU32 text = accent ? Ink() : IM_COL32_WHITE;
        dl->AddRectFilled(p, q, Fade(WithAlpha(c0, held ? 0.8f : hovered ? 1.f : 0.9f)), 9.f);
        const ImVec2 ls = TextSize(s_fontSemi, 12.f, label);
        const float total = (icon ? 22.f : 0.f) + ls.x;
        const float x = std::round(p.x + (width - total) * 0.5f), cy = p.y + h * 0.5f;
        if (icon) IconText(dl, {x + 7.f, cy}, icon, 12.f, Fade(text));
        dl->AddText(s_fontSemi, 12.f, {x + (icon ? 22.f : 0.f), std::round(cy - ls.y * 0.5f)}, Fade(text), label);
        return clicked;
    }

    bool PillButton(const char* id, const char* label, ImVec2 p, float w, bool primary)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float h = 28.f;
        ImGui::SetCursorScreenPos(p);
        const bool clicked = ImGui::InvisibleButton(id, {w, h});
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 q = {p.x + w, p.y + h};
        if (primary) dl->AddRectFilled(p, q, Fade(A1(hovered ? 1.f : 0.9f)), 8.f);
        else
        {
            dl->AddRectFilled(p, q, Fade(hovered ? kS4 : kS3), 8.f);
            dl->AddRect(p, q, Fade(hovered ? kLine2 : kLine), 8.f);
        }
        const ImVec2 ls = TextSize(s_fontSemi, 12.f, label);
        dl->AddText(s_fontSemi, 12.f, {std::round(p.x + (w - ls.x) * 0.5f), std::round(p.y + (h - ls.y) * 0.5f)}, Fade(primary ? Ink() : kT1), label);
        return clicked;
    }

    // ---- group card: the content is drawn on channel 1, the card behind it on channel 0 once its
    // height is known.
    namespace
    {
        struct Group { ImDrawList* dl; ImVec2 p; float width; };
        std::vector<Group> s_groups;
        constexpr float kGroupPad = 14.f;
    }

    void BeginGroup(float width)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        s_groups.push_back({dl, p, width});
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);
        ImGui::SetCursorScreenPos({p.x + kGroupPad, p.y + kGroupPad});
        ImGui::Indent(kGroupPad);
    }

    void EndGroup()
    {
        if (s_groups.empty()) return;
        const Group g = s_groups.back();
        s_groups.pop_back();
        ImGui::Unindent(kGroupPad);
        const float bottom = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y + kGroupPad;
        g.dl->ChannelsSetCurrent(0);
        g.dl->AddRectFilled(g.p, {g.p.x + g.width, bottom}, Fade(kS2), 12.f);
        g.dl->AddRect(g.p, {g.p.x + g.width, bottom}, Fade(kLine), 12.f);
        g.dl->ChannelsMerge();
        ImGui::SetCursorScreenPos(g.p);
        ImGui::Dummy({g.width, bottom - g.p.y});
    }
}
