// HUD editor: drag HUD elements (snapping to the screen and to other elements' edges and centres),
// resize them (corner handle, mouse wheel, mini toolbar), nudge the selected one with the arrow keys.
#include "ui.h"

namespace Ui
{
    namespace
    {
        constexpr float kMinScale = 0.5f, kMaxScale = 3.f;
        float s_resizeStart = 1.f;    // scale when the resize began
        ImVec2 s_resizeBase{};        // unscaled size of the element being resized
        ImVec2 s_resizeGrab{};        // mouse offset from the bottom-right corner when grabbed
        float s_toolbarHover[3] = {};

        bool Visible(const Module* m) { return m->enabled && m->hud && m->hudSize.x > 0.f; }

        // Place an element with its top-left at p (screen px), anchored to the nearer side so elements
        // whose width changes (module list) grow away from the edge.
        void SetPosition(Module* m, ImVec2 p, ImVec2 size)
        {
            const ImVec2 d = ImGui::GetIO().DisplaySize;
            m->hudRight = p.x + size.x * 0.5f > d.x * 0.5f;
            m->hudX = (m->hudRight ? p.x + size.x : p.x) / d.x;
            m->hudY = p.y / d.y;
        }

        // New size, top-left kept where it is.
        void SetScale(Module* m, float scale)
        {
            scale = std::clamp(std::round(scale * 100.f) / 100.f, kMinScale, kMaxScale);
            const ImVec2 base = {m->hudSize.x / m->hudScale, m->hudSize.y / m->hudScale};
            m->hudScale = scale;
            m->hudSize = {base.x * scale, base.y * scale};
            SetPosition(m, m->hudPos, m->hudSize);
        }

        void ResetElement(Module* m)
        {
            m->hudX = m->hudY = -1.f;
            m->hudRight = false;
            m->hudScale = 1.f;
        }

        // Small square icon button (mini toolbar).
        bool IconButton(ImDrawList* dl, const char* id, ImVec2 p, float s, unsigned icon, bool danger = false)
        {
            ImGui::SetCursorScreenPos(p);
            const bool clicked = ImGui::InvisibleButton(id, {s, s});
            const bool over = ImGui::IsItemHovered();
            if (over) dl->AddRectFilled(p, {p.x + s, p.y + s}, Fade(danger ? WithAlpha(kDanger, 0.16f) : kS4), 7.f);
            IconText(dl, {p.x + s * 0.5f, p.y + s * 0.5f}, icon, 11.f, Fade(danger && over ? kDanger : over ? kT1 : kT2));
            return clicked;
        }
    }

    void DashedRect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float dash = 6.f, float gap = 4.f)
    {
        auto line = [&](ImVec2 p, ImVec2 q) {
            const float len = std::max(std::fabs(q.x - p.x), std::fabs(q.y - p.y));
            const ImVec2 d = {(q.x - p.x) / std::max(len, 1.f), (q.y - p.y) / std::max(len, 1.f)};
            for (float s = 0.f; s < len; s += dash + gap)
            {
                const float e = std::min(s + dash, len);
                dl->AddLine({p.x + d.x * s, p.y + d.y * s}, {p.x + d.x * e, p.y + d.y * e}, col, 1.f);
            }
        };
        line(a, {b.x, a.y});
        line({b.x, a.y}, b);
        line(b, {a.x, b.y});
        line({a.x, b.y}, a);
    }

    // Drawn into the background list before the HUD so the elements stay bright above the dim.
    void DrawHudEditorBackdrop()
    {
        const ImVec2 d = ImGui::GetIO().DisplaySize;
        const float a = EaseOutCubic(s_hudEditT);
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        dl->AddRectFilled({0, 0}, d, IM_COL32(4, 4, 8, int(110 * a)));
        for (float x = 40.f; x < d.x; x += 40.f) dl->AddLine({x, 0}, {x, d.y}, IM_COL32(255, 255, 255, int(6 * a)));
        for (float y = 40.f; y < d.y; y += 40.f) dl->AddLine({0, y}, {d.x, y}, IM_COL32(255, 255, 255, int(6 * a)));
        dl->AddLine({d.x * 0.5f, 0}, {d.x * 0.5f, d.y}, IM_COL32(255, 255, 255, int(20 * a)));
        dl->AddLine({0, d.y * 0.5f}, {d.x, d.y * 0.5f}, IM_COL32(255, 255, 255, int(20 * a)));
    }

    // Snap the dragged element: its left / centre / right (top / middle / bottom) to the screen margins
    // and centre, other elements' edges and centres, and next to other elements with a small gap.
    ImVec2 SnapPosition(Module* self, ImVec2 p, ImVec2 size, float& guideX, float& guideY)
    {
        const ImVec2 d = ImGui::GetIO().DisplaySize;
        const float threshold = 6.f, margin = 14.f, gap = 6.f;
        enum : int { Start = 1, Mid = 2, End = 4 };
        struct Line { float at; int anchors; };
        std::vector<Line> xs = {{margin, Start}, {d.x * 0.5f, Mid}, {d.x - margin, End}};
        std::vector<Line> ys = {{margin, Start}, {d.y * 0.5f, Mid}, {d.y - margin, End}};
        for (Module* o : Modules::All())
        {
            if (o == self || !Visible(o)) continue;
            const ImVec2 a = o->hudPos, b = {a.x + o->hudSize.x, a.y + o->hudSize.y};
            xs.push_back({a.x, Start | End});
            xs.push_back({b.x, Start | End});
            xs.push_back({(a.x + b.x) * 0.5f, Mid});
            xs.push_back({b.x + gap, Start});
            xs.push_back({a.x - gap, End});
            ys.push_back({a.y, Start | End});
            ys.push_back({b.y, Start | End});
            ys.push_back({(a.y + b.y) * 0.5f, Mid});
            ys.push_back({b.y + gap, Start});
            ys.push_back({a.y - gap, End});
        }
        auto snap = [&](const std::vector<Line>& lines, float pos, float len, float& guide) {
            const float offsets[3] = {0.f, len * 0.5f, len};
            float best = threshold, out = pos;
            guide = -1.f;
            for (const Line& l : lines)
                for (int k = 0; k < 3; ++k)
                    if ((l.anchors & (1 << k)) && std::fabs(pos + offsets[k] - l.at) < best)
                    {
                        best = std::fabs(pos + offsets[k] - l.at);
                        out = l.at - offsets[k];
                        guide = l.at;
                    }
            return out;
        };
        ImVec2 out = {snap(xs, p.x, size.x, guideX), snap(ys, p.y, size.y, guideY)};
        out.x = std::clamp(out.x, 0.f, std::max(d.x - size.x, 0.f));
        out.y = std::clamp(out.y, 0.f, std::max(d.y - size.y, 0.f));
        return out;
    }

    void DrawHudEditor()
    {
        ImGuiIO& io = ImGui::GetIO();
        const ImVec2 d = io.DisplaySize;
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, EaseOutCubic(s_hudEditT));
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(d);
        ImGui::PushFont(s_fontRegular, 13.f);
        ImGui::Begin("##hudeditor", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        int count = 0;
        for (Module* m : Modules::All()) count += Visible(m);
        if (s_hudSelected && !Visible(s_hudSelected)) s_hudSelected = nullptr;
        const bool freeMove = io.KeyShift || !s_hudSnap;

        // Toolbars are submitted first so their buttons win clicks over elements beneath them, but
        // drawn on channel 1 so they stay on top.
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);

        // ---- main toolbar (top centre): title + hint | Snap switch | Reset all | Done
        {
            const char* title = "HUD editor";
            const char* hint = count ? "Drag to move  \xC2\xB7  drag the corner or scroll to resize  \xC2\xB7  Shift: no snapping"
                                     : "Turn on HUD modules to place them here";
            const float h = 52.f, pad = 10.f, tile = 32.f;
            const float textW = std::max(TextSize(s_fontSemi, 13.f, title).x, TextSize(s_fontRegular, 11.5f, hint).x);
            const float snapW = 24.f + TextSize(s_fontMedium, 12.f, "Snap").x + 8.f + kSmallSwitchW + 12.f;
            const float resetW = TextSize(s_fontSemi, 12.f, "Reset all").x + 26.f, doneW = TextSize(s_fontSemi, 12.f, "Done").x + 34.f;
            const float w = pad + tile + 10.f + textW + 20.f + snapW + 6.f + resetW + 6.f + doneW + pad;
            const ImVec2 tp = {std::round((d.x - w) * 0.5f), 18.f}, tq = {tp.x + w, tp.y + h};
            dl->PushClipRectFullScreen();
            OuterShadow(dl, tp, tq, 14.f, Fade(IM_COL32(0, 0, 0, 140)), 30.f, 10.f);
            dl->PopClipRect();
            dl->AddRectFilled(tp, tq, Fade(kS1), 14.f);
            dl->AddRect(tp, tq, Fade(kLine2), 14.f);
            // Block clicks on the toolbar from reaching elements below it (buttons are submitted after,
            // allowed to overlap).
            ImGui::SetCursorScreenPos(tp);
            ImGui::SetNextItemAllowOverlap();
            ImGui::InvisibleButton("##toolbar", {w, h});

            const float cy = tp.y + h * 0.5f;
            const ImVec2 ip = {tp.x + pad, cy - tile * 0.5f};
            dl->AddRectFilled(ip, {ip.x + tile, ip.y + tile}, Fade(A1()), 9.f);
            IconText(dl, {ip.x + tile * 0.5f, cy}, 0xE7F8 /* screen */, 14.f, Fade(Ink()));
            const float tx = ip.x + tile + 10.f;
            const float th = TextSize(s_fontSemi, 13.f, "Ag").y, hh = TextSize(s_fontRegular, 11.5f, "Ag").y;
            const float ty = std::round(cy - (th + 2.f + hh) * 0.5f);
            dl->AddText(s_fontSemi, 13.f, {tx, ty}, Fade(kT1), title);
            dl->AddText(s_fontRegular, 11.5f, {tx, ty + th + 2.f}, Fade(kT3), hint);

            float x = tx + textW + 20.f;
            dl->AddLine({x - 10.f, tp.y + 12.f}, {x - 10.f, tq.y - 12.f}, Fade(kLine));
            {
                // Snap: label + small switch, the whole thing clickable.
                const ImVec2 sp = {x, cy - 15.f};
                ImGui::SetCursorScreenPos(sp);
                if (ImGui::InvisibleButton("##snap", {snapW, 30.f})) s_hudSnap = !s_hudSnap;
                s_toolbarHover[0] = Approach(s_toolbarHover[0], ImGui::IsItemHovered() ? 1.f : 0.f, 10.f);
                dl->AddRectFilled(sp, {sp.x + snapW, sp.y + 30.f}, Fade(WithAlpha(IM_COL32(255, 255, 255, 10), s_toolbarHover[0])), 8.f);
                IconText(dl, {sp.x + 14.f, cy}, 0xE80A /* grid */, 12.f, Fade(s_hudSnap ? A1() : kT3));
                const ImVec2 ls = TextSize(s_fontMedium, 12.f, "Snap");
                dl->AddText(s_fontMedium, 12.f, {sp.x + 26.f, std::round(cy - ls.y * 0.5f)}, Fade(kT1), "Snap");
                static float snapAnim = 1.f;
                snapAnim = Approach(snapAnim, s_hudSnap ? 1.f : 0.f, 8.f);
                Switch(dl, {sp.x + snapW - 6.f - kSmallSwitchW, cy - kSmallSwitchH * 0.5f}, EaseOutCubic(snapAnim), true, s_toolbarHover[0]);
                x += snapW + 6.f;
            }
            if (PillButton("##reset", "Reset all", {x, cy - 14.f}, resetW, false))
            {
                for (Module* m : Modules::All()) ResetElement(m);
                s_hudSelected = nullptr;
                NotifyInfo("HUD editor", "Every element back to its default place and size", 0xE72C, 2.f);
            }
            x += resetW + 6.f;
            if (PillButton("##done", "Done", {x, cy - 14.f}, doneW, true)) s_hudEdit = false;
        }

        // ---- mini toolbar of the selected element: name | - size + | reset | hide
        if (Module* m = s_hudSelected; m && !s_dragging && !s_hudResizing)
        {
            char pct[16];
            snprintf(pct, sizeof pct, "%d%%", int(std::round(m->hudScale * 100.f)));
            const float h = 34.f, bs = 24.f;
            const float nameW = std::min(TextSize(s_fontSemi, 12.f, m->name).x, 160.f), pctW = 42.f;
            const float w = 12.f + nameW + 12.f + bs + pctW + bs + 8.f + bs + 2.f + bs + 6.f;
            const ImVec2 ea = {m->hudPos.x - 4.f, m->hudPos.y - 4.f}, eb = {m->hudPos.x + m->hudSize.x + 4.f, m->hudPos.y + m->hudSize.y + 4.f};
            ImVec2 p = {std::clamp(ea.x, 8.f, d.x - w - 8.f), eb.y + 8.f};
            if (p.y + h > d.y - 8.f) p.y = ea.y - 8.f - h; // above when there is no room below
            const ImVec2 q = {p.x + w, p.y + h};
            dl->PushClipRectFullScreen();
            OuterShadow(dl, p, q, 10.f, Fade(IM_COL32(0, 0, 0, 120)), 20.f, 6.f);
            dl->PopClipRect();
            dl->AddRectFilled(p, q, Fade(kS2), 10.f);
            dl->AddRect(p, q, Fade(kLine2), 10.f);
            ImGui::SetCursorScreenPos(p);
            ImGui::SetNextItemAllowOverlap();
            ImGui::InvisibleButton("##minibar", {w, h});
            const float cy = p.y + h * 0.5f;
            const float nh = TextSize(s_fontSemi, 12.f, "Ag").y;
            TextEllipsis(dl, s_fontSemi, 12.f, {p.x + 12.f, std::round(cy - nh * 0.5f)}, Fade(kT1), m->name, nameW + 1.f);
            float x = p.x + 12.f + nameW + 12.f;
            dl->AddLine({x - 6.f, p.y + 8.f}, {x - 6.f, q.y - 8.f}, Fade(kLine));
            const float by = cy - bs * 0.5f;
            if (IconButton(dl, "##smaller", {x, by}, bs, 0xE738 /* minus */)) SetScale(m, m->hudScale - 0.1f);
            x += bs;
            const ImVec2 ps = TextSize(s_fontMono, 11.f, pct);
            dl->AddText(s_fontMono, 11.f, {std::round(x + (pctW - ps.x) * 0.5f), std::round(cy - ps.y * 0.5f)}, Fade(kT1), pct);
            x += pctW;
            if (IconButton(dl, "##bigger", {x, by}, bs, 0xE710 /* plus */)) SetScale(m, m->hudScale + 0.1f);
            x += bs + 8.f;
            dl->AddLine({x - 4.f, p.y + 8.f}, {x - 4.f, q.y - 8.f}, Fade(kLine));
            if (IconButton(dl, "##resetone", {x, by}, bs, 0xE72C /* refresh */)) ResetElement(m);
            x += bs + 2.f;
            if (IconButton(dl, "##hide", {x, by}, bs, 0xED1A /* hide */, true))
            {
                Modules::SetEnabled(*m, false);
                Notify(m->name, false);
                s_hudSelected = nullptr;
            }
        }
        dl->ChannelsSetCurrent(0);

        // ---- elements
        float guideX = -1.f, guideY = -1.f;
        Module* hoveredElement = nullptr;
        for (Module* m : Modules::All())
        {
            if (!Visible(m)) continue;
            const float pad = 4.f;
            const ImVec2 a = {m->hudPos.x - pad, m->hudPos.y - pad}, b = {m->hudPos.x + m->hudSize.x + pad, m->hudPos.y + m->hudSize.y + pad};
            ImGui::PushID(m->name);

            // Resize handle (bottom-right corner), submitted before the body so it wins the click.
            const float hs = 14.f;
            ImGui::SetCursorScreenPos({b.x - hs * 0.5f - 2.f, b.y - hs * 0.5f - 2.f});
            ImGui::InvisibleButton("##resize", {hs + 4.f, hs + 4.f});
            const bool handleHover = ImGui::IsItemHovered(), handleActive = ImGui::IsItemActive();
            if (ImGui::IsItemActivated())
            {
                s_hudResizing = m;
                s_hudSelected = m;
                s_resizeStart = m->hudScale;
                s_resizeBase = {m->hudSize.x / m->hudScale, m->hudSize.y / m->hudScale};
                s_resizeGrab = {io.MousePos.x - (m->hudPos.x + m->hudSize.x), io.MousePos.y - (m->hudPos.y + m->hudSize.y)};
            }
            if (handleHover || handleActive) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);

            ImGui::SetCursorScreenPos(a);
            ImGui::InvisibleButton("##hud", {b.x - a.x, b.y - a.y});
            const bool hovered = ImGui::IsItemHovered() || handleHover, active = ImGui::IsItemActive();
            if (ImGui::IsItemActivated())
            {
                s_dragging = m;
                s_hudSelected = m;
                s_dragOffset = {io.MousePos.x - m->hudPos.x, io.MousePos.y - m->hudPos.y};
            }
            ImGui::PopID();
            if (hovered) hoveredElement = m;

            if (active && s_dragging == m)
            {
                const ImVec2 want = {io.MousePos.x - s_dragOffset.x, io.MousePos.y - s_dragOffset.y};
                ImVec2 p = want;
                if (freeMove)
                {
                    p.x = std::clamp(p.x, 0.f, std::max(d.x - m->hudSize.x, 0.f));
                    p.y = std::clamp(p.y, 0.f, std::max(d.y - m->hudSize.y, 0.f));
                }
                else p = SnapPosition(m, want, m->hudSize, guideX, guideY);
                m->hudPos = p;
                SetPosition(m, p, m->hudSize);
            }
            if (handleActive && s_hudResizing == m && s_resizeBase.x > 0.f && s_resizeBase.y > 0.f)
            {
                // Scale from the corner's distance to the top-left (aspect kept); snaps to 100%.
                const float rx = (io.MousePos.x - s_resizeGrab.x - m->hudPos.x) / s_resizeBase.x;
                const float ry = (io.MousePos.y - s_resizeGrab.y - m->hudPos.y) / s_resizeBase.y;
                float scale = std::max(rx, ry);
                if (!freeMove && std::fabs(scale - 1.f) < 0.05f) scale = 1.f;
                SetScale(m, scale);
            }

            // Frame: dashed when idle, accent when hovered / selected / dragged.
            const bool selected = s_hudSelected == m;
            const bool busy = active || handleActive;
            if (hovered || busy || selected) dl->AddRectFilled(a, b, Fade(A1(busy ? 0.1f : 0.06f)), 8.f);
            if (busy || selected) dl->AddRect(a, b, Fade(A1()), 8.f, 0, 1.5f);
            else if (hovered) dl->AddRect(a, b, Fade(A1(0.6f)), 8.f, 0, 1.2f);
            else DashedRect(dl, a, b, Fade(IM_COL32(255, 255, 255, 60)));

            if (hovered || busy || selected)
            {
                // Corner handle.
                const ImVec2 hc = {b.x, b.y};
                dl->AddCircleFilled(hc, handleHover || handleActive ? 6.f : 5.f, Fade(IM_COL32_WHITE), 20);
                dl->AddCircle(hc, handleHover || handleActive ? 6.f : 5.f, Fade(A1()), 20, 1.5f);
            }
            if ((hovered || busy) && !(selected && !busy && !s_dragging))
            {
                // Name tag above the element (below when there is no room above); size while resizing.
                char tag[64];
                if (handleActive) snprintf(tag, sizeof tag, "%d%%", int(std::round(m->hudScale * 100.f)));
                else snprintf(tag, sizeof tag, "%s", m->name);
                const ImVec2 ns = TextSize(handleActive ? s_fontMono : s_fontSemi, 12.f, tag);
                ImVec2 tp = {a.x, a.y - ns.y - 12.f};
                if (tp.y < 4.f) tp.y = b.y + 6.f;
                dl->AddRectFilled(tp, {tp.x + ns.x + 14.f, tp.y + ns.y + 8.f}, Fade(A1()), 6.f);
                dl->AddText(handleActive ? s_fontMono : s_fontSemi, 12.f, {tp.x + 7.f, tp.y + 4.f}, Fade(Ink()), tag);
            }
        }

        // Mouse wheel over an element resizes it.
        if (hoveredElement && io.MouseWheel != 0.f && !s_dragging) SetScale(hoveredElement, hoveredElement->hudScale + io.MouseWheel * 0.05f);

        // Arrow keys nudge the selected element (Shift: 10 px).
        if (Module* m = s_hudSelected; m && !s_dragging && !s_hudResizing)
        {
            const float step = io.KeyShift ? 10.f : 1.f;
            ImVec2 move{};
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) move.x -= step;
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) move.x += step;
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) move.y -= step;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) move.y += step;
            if (move.x != 0.f || move.y != 0.f)
            {
                ImVec2 p = {std::clamp(m->hudPos.x + move.x, 0.f, std::max(d.x - m->hudSize.x, 0.f)),
                            std::clamp(m->hudPos.y + move.y, 0.f, std::max(d.y - m->hudSize.y, 0.f))};
                m->hudPos = p;
                SetPosition(m, p, m->hudSize);
            }
        }

        // A click on empty space clears the selection.
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered()) s_hudSelected = nullptr;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) s_dragging = nullptr, s_hudResizing = nullptr;

        // Snap guides: full-screen accent lines.
        if (guideX >= 0.f) dl->AddLine({guideX, 0}, {guideX, d.y}, Fade(A1(0.75f)), 1.f);
        if (guideY >= 0.f) dl->AddLine({0, guideY}, {d.x, guideY}, Fade(A1(0.75f)), 1.f);
        dl->ChannelsMerge();

        ImGui::End();
        ImGui::PopFont();
        ImGui::PopStyleVar();
    }
}
