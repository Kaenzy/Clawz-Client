// Color setting row: preset swatches + a custom HSV picker (one open at a time, s_picker).
#include "ui.h"

namespace Ui
{
    // ---- Color picker (one open at a time). HSV is kept separately so the hue survives dragging
    // through grey/black, where it can't be recovered from RGB.
    float s_pickH = 0.f, s_pickS = 0.f, s_pickV = 1.f;
    char s_hex[12] = {};

    ImU32 HsvToU32(float h, float s, float v, float a = 1.f)
    {
        float r, g, b;
        ImGui::ColorConvertHSVtoRGB(h, s, v, r, g, b);
        return ImGui::ColorConvertFloat4ToU32({r, g, b, a});
    }

    void SyncPickerFrom(const Setting& s)
    {
        ImVec4 c = ImGui::ColorConvertU32ToFloat4(s.color);
        float h, sat, v;
        ImGui::ColorConvertRGBtoHSV(c.x, c.y, c.z, h, sat, v);
        if (sat > 0.001f && v > 0.001f) s_pickH = h; // keep the previous hue for greys
        s_pickS = sat;
        s_pickV = v;
    }

    void FormatHex(const Setting& s)
    {
        const uint32_t c = s.color;
        if (s.alpha) snprintf(s_hex, sizeof s_hex, "%02X%02X%02X%02X", c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, (c >> 24) & 0xFF);
        else snprintf(s_hex, sizeof s_hex, "%02X%02X%02X", c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF);
    }

    void Checker(ImDrawList* dl, ImVec2 a, ImVec2 b, float cell = 6.f)
    {
        dl->AddRectFilled(a, b, Fade(IM_COL32(200, 200, 205, 255)));
        dl->PushClipRect(a, b, true);
        for (float y = a.y, row = 0; y < b.y; y += cell, ++row)
            for (float x = a.x + (static_cast<int>(row) % 2) * cell; x < b.x; x += cell * 2)
                dl->AddRectFilled({x, y}, {x + cell, y + cell}, Fade(IM_COL32(150, 150, 158, 255)));
        dl->PopClipRect();
    }

    // Gradients and the checkerboard can't be drawn rounded, so cover each corner outside the
    // quarter circle with the background color (triangle fan from the corner to the arc).
    void RoundCorners(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, ImU32 bg)
    {
        const struct { ImVec2 corner, center; float start; } corners[] = {
            {{a.x, a.y}, {a.x + r, a.y + r}, 3.14159265f},          // top-left
            {{b.x, a.y}, {b.x - r, a.y + r}, 4.71238898f},          // top-right
            {{b.x, b.y}, {b.x - r, b.y - r}, 0.f},                  // bottom-right
            {{a.x, b.y}, {a.x + r, b.y - r}, 1.57079633f},          // bottom-left
        };
        const int steps = 8;
        for (const auto& c : corners)
            for (int i = 0; i < steps; ++i)
            {
                const float t0 = c.start + 1.57079633f * i / steps, t1 = c.start + 1.57079633f * (i + 1) / steps;
                dl->AddTriangleFilled(c.corner, {c.center.x + std::cos(t0) * r, c.center.y + std::sin(t0) * r},
                                      {c.center.x + std::cos(t1) * r, c.center.y + std::sin(t1) * r}, bg);
            }
    }

    void ColorPickerPanel(Setting& s, float width)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float pad = 14.f, svH = 140.f, barH = 12.f, sideW = std::min(150.f, std::floor(width * 0.36f)), gap = 14.f;
        const float h = pad + svH + 14.f + barH + (s.alpha ? 12.f + barH : 0.f) + pad;
        const ImVec2 q = {p.x + width, p.y + h};
        dl->AddRectFilled(p, q, Fade(kCard), 12.f);
        dl->AddRect(p, q, Fade(kLine), 12.f);

        ImVec4 cur = ImGui::ColorConvertU32ToFloat4(s.color);
        float alpha = s.alpha ? cur.w : 1.f;
        bool changed = false;
        ImGuiIO& io = ImGui::GetIO();

        // Saturation (x) / value (y) square for the current hue.
        const ImVec2 sv0 = {p.x + pad, p.y + pad}, sv1 = {q.x - pad - sideW - gap, sv0.y + svH};
        const ImU32 hue = HsvToU32(s_pickH, 1.f, 1.f);
        dl->AddRectFilledMultiColor(sv0, sv1, Fade(IM_COL32_WHITE), Fade(hue), Fade(hue), Fade(IM_COL32_WHITE));
        dl->AddRectFilledMultiColor(sv0, sv1, 0, 0, Fade(IM_COL32_BLACK), Fade(IM_COL32_BLACK));
        RoundCorners(dl, sv0, sv1, 6.f, Fade(kCard));
        dl->AddRect(sv0, sv1, Fade(kLine), 6.f);
        ImGui::SetCursorScreenPos(sv0);
        ImGui::InvisibleButton("##sv", {sv1.x - sv0.x, sv1.y - sv0.y});
        if (ImGui::IsItemActive())
        {
            s_pickS = std::clamp((io.MousePos.x - sv0.x) / (sv1.x - sv0.x), 0.f, 1.f);
            s_pickV = 1.f - std::clamp((io.MousePos.y - sv0.y) / (sv1.y - sv0.y), 0.f, 1.f);
            changed = true;
        }
        const ImVec2 knob = {sv0.x + s_pickS * (sv1.x - sv0.x), sv0.y + (1.f - s_pickV) * (sv1.y - sv0.y)};
        dl->AddCircleFilled(knob, 7.f, Fade(HsvToU32(s_pickH, s_pickS, s_pickV)), 20);
        dl->AddCircle(knob, 7.f, Fade(IM_COL32_WHITE), 20, 2.f);
        dl->AddCircle(knob, 8.5f, Fade(IM_COL32(0, 0, 0, 90)), 20, 1.f);

        // Hue bar.
        const ImVec2 h0 = {sv0.x, sv1.y + 14.f}, h1 = {sv1.x, h0.y + barH};
        const float segW = (h1.x - h0.x) / 6.f;
        for (int i = 0; i < 6; ++i)
        {
            const ImU32 a = HsvToU32(i / 6.f, 1.f, 1.f), b = HsvToU32((i + 1) / 6.f, 1.f, 1.f);
            dl->AddRectFilledMultiColor({h0.x + segW * i, h0.y}, {h0.x + segW * (i + 1) + (i < 5 ? 1.f : 0.f), h1.y}, Fade(a), Fade(b), Fade(b), Fade(a));
        }
        RoundCorners(dl, h0, h1, barH * 0.5f, Fade(kCard));
        ImGui::SetCursorScreenPos({h0.x, h0.y - 4.f});
        ImGui::InvisibleButton("##hue", {h1.x - h0.x, barH + 8.f});
        if (ImGui::IsItemActive())
        {
            s_pickH = std::clamp((io.MousePos.x - h0.x) / (h1.x - h0.x), 0.f, 0.9999f);
            changed = true;
        }
        const float hx = h0.x + s_pickH * (h1.x - h0.x);
        dl->AddRectFilled({hx - 3.f, h0.y - 3.f}, {hx + 3.f, h1.y + 3.f}, Fade(IM_COL32_WHITE), 2.f);
        dl->AddRect({hx - 3.f, h0.y - 3.f}, {hx + 3.f, h1.y + 3.f}, Fade(IM_COL32(0, 0, 0, 90)), 2.f);

        // Opacity bar.
        if (s.alpha)
        {
            const ImVec2 a0 = {sv0.x, h1.y + 12.f}, a1 = {sv1.x, a0.y + barH};
            Checker(dl, a0, a1, 7.f);
            const ImU32 solid = HsvToU32(s_pickH, s_pickS, s_pickV), clear = HsvToU32(s_pickH, s_pickS, s_pickV, 0.f);
            dl->AddRectFilledMultiColor(a0, a1, Fade(clear), Fade(solid), Fade(solid), Fade(clear));
            RoundCorners(dl, a0, a1, barH * 0.5f, Fade(kCard));
            ImGui::SetCursorScreenPos({a0.x, a0.y - 4.f});
            ImGui::InvisibleButton("##alpha", {a1.x - a0.x, barH + 8.f});
            if (ImGui::IsItemActive())
            {
                alpha = std::clamp((io.MousePos.x - a0.x) / (a1.x - a0.x), 0.f, 1.f);
                changed = true;
            }
            const float ax = a0.x + alpha * (a1.x - a0.x);
            dl->AddRectFilled({ax - 3.f, a0.y - 3.f}, {ax + 3.f, a1.y + 3.f}, Fade(IM_COL32_WHITE), 2.f);
            dl->AddRect({ax - 3.f, a0.y - 3.f}, {ax + 3.f, a1.y + 3.f}, Fade(IM_COL32(0, 0, 0, 90)), 2.f);
        }

        // Preview + hex.
        const ImVec2 pv0 = {sv1.x + gap, sv0.y}, pv1 = {q.x - pad, sv0.y + 64.f};
        if (s.alpha) Checker(dl, pv0, pv1, 8.f); // transparency backdrop only where opacity exists
        dl->AddRectFilled(pv0, pv1, Fade(s.alpha ? s.color : (s.color | 0xFF000000)), 8.f);
        RoundCorners(dl, pv0, pv1, 8.f, Fade(kCard));
        dl->AddRect(pv0, pv1, Fade(IM_COL32(255, 255, 255, 40)), 8.f);

        const ImVec2 hx0 = {pv0.x, pv1.y + 14.f}, hx1 = {pv1.x, hx0.y + 36.f};
        dl->AddRectFilled(hx0, hx1, Fade(kPanel), 8.f);
        dl->AddRect(hx0, hx1, Fade(kLine), 8.f);
        dl->AddText(s_fontMono, 13.f, {hx0.x + 12.f, hx0.y + 10.f}, Fade(kTextDim), "#");
        ImGui::SetCursorScreenPos({hx0.x + 26.f, hx0.y + 6.f});
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, A1(0.35f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, 4});
        ImGui::SetNextItemWidth(hx1.x - hx0.x - 34.f);
        if (ImGui::InputText("##hex", s_hex, s.alpha ? 9 : 7, ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase))
        {
            const size_t len = strlen(s_hex);
            if (len == 6 || (s.alpha && len == 8))
            {
                const uint32_t v = static_cast<uint32_t>(strtoul(s_hex, nullptr, 16));
                const uint32_t r = len == 8 ? v >> 24 : v >> 16, g = len == 8 ? (v >> 16) & 0xFF : (v >> 8) & 0xFF,
                               b = len == 8 ? (v >> 8) & 0xFF : v & 0xFF, a = len == 8 ? v & 0xFF : static_cast<uint32_t>(alpha * 255.f + 0.5f);
                s.color = IM_COL32(r, g, b, a);
                SyncPickerFrom(s);
            }
        }
        const bool hexActive = ImGui::IsItemActive();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);

        if (changed)
        {
            s.color = HsvToU32(s_pickH, s_pickS, s_pickV, alpha);
            FormatHex(s);
        }
        else if (!hexActive)
            FormatHex(s); // keep the field in sync with presets and other changes

        ImVec4 rgb = ImGui::ColorConvertU32ToFloat4(s.color);
        char info[48];
        if (s.alpha) snprintf(info, sizeof info, "RGB %d, %d, %d\nOpacity %d%%", int(rgb.x * 255 + .5f), int(rgb.y * 255 + .5f), int(rgb.z * 255 + .5f), int(rgb.w * 100 + .5f));
        else snprintf(info, sizeof info, "RGB %d, %d, %d", int(rgb.x * 255 + .5f), int(rgb.y * 255 + .5f), int(rgb.z * 255 + .5f));
        dl->AddText(s_fontRegular, 13.f, {hx0.x + 2.f, hx1.y + 10.f}, Fade(kTextDim), info);

        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy({width, h});
    }

    // Label, preset swatches and a custom swatch (hue ring) that opens the picker below. The swatches
    // sit beside the label when there is room, else on their own line.
    void ColorRow(Setting& s, float width)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImU32 palette[] = {A1(), IM_COL32(243, 243, 248, 255), IM_COL32(255, 107, 107, 255), IM_COL32(255, 200, 87, 255),
                                 IM_COL32(74, 222, 128, 255), IM_COL32(92, 200, 255, 255), IM_COL32(244, 114, 182, 255), IM_COL32(20, 20, 26, 255)};
        const int n = IM_ARRAYSIZE(palette);
        const float d = 22.f, gap = 8.f, swatchesW = d * (n + 1) + gap * n; // presets + the custom-color swatch
        const bool open = s_picker == &s;
        const char* desc = open ? "Custom color" : s.Description();
        const float labelW = TextSize(s_fontMedium, 13.f, s.Title()).x;
        const bool inline_ = labelW + 16.f + swatchesW <= width;
        const float descH = WrappedHeight(s_fontRegular, 12.f, desc, inline_ ? width - swatchesW - 16.f : width, 16.f, 2);
        const float head = 18.f + (descH > 0.f ? 2.f + descH : 0.f);
        const float h = inline_ ? std::max(head, d + 6.f) : head + 10.f + d + 6.f;
        ImGui::PushID(s.name);
        ImGui::Dummy({width, h});
        const bool rowHovered = ImGui::IsItemHovered();
        s.hover = Approach(s.hover, rowHovered ? 1.f : 0.f, 8.f);

        const float off = std::round((18.f - TextSize(s_fontMedium, 13.f, "Ag").y) * 0.5f);
        const float textTop = inline_ && descH <= 0.f ? std::round(p.y + (h - 18.f) * 0.5f) : p.y;
        TextEllipsis(dl, s_fontMedium, 13.f, {p.x, textTop + off}, Fade(kT1), s.Title(), inline_ ? width - swatchesW - 16.f : width);
        if (descH > 0.f) TextWrapped(dl, s_fontRegular, 12.f, {p.x, textTop + 20.f}, Fade(kT3), desc, inline_ ? width - swatchesW - 16.f : width, 16.f, 2);

        const float cy = std::round(inline_ ? p.y + h * 0.5f : p.y + head + 10.f + 3.f + d * 0.5f);
        float x = inline_ ? p.x + width - swatchesW : p.x;
        const uint32_t rgbMask = 0x00FFFFFF; // presets match on color; opacity is kept
        bool isPreset = false;
        auto ring = [&](ImVec2 c, ImU32 col) { dl->AddCircle(c, d * 0.5f + 3.f, Fade(col), 32, 2.f); };
        for (int i = 0; i < n; ++i)
        {
            const ImVec2 c = {x + d * 0.5f, cy};
            ImGui::SetCursorScreenPos({c.x - d * 0.5f, c.y - d * 0.5f});
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##swatch", {d, d}))
            {
                s.color = (palette[i] & rgbMask) | (s.color & ~rgbMask);
                SyncPickerFrom(s);
            }
            const bool over = ImGui::IsItemHovered();
            ImGui::PopID();
            const bool selected = (s.color & rgbMask) == (palette[i] & rgbMask);
            isPreset |= selected;
            dl->AddCircleFilled(c, d * 0.5f + (over ? 1.f : 0.f), Fade(palette[i] | 0xFF000000), 32);
            dl->AddCircle(c, d * 0.5f - 0.5f, Fade(IM_COL32(255, 255, 255, 30)), 32, 1.f);
            if (selected && !open) ring(c, kT1);
            x += d + gap;
        }

        // Custom swatch: a hue ring around the current color; opens the picker.
        const ImVec2 c = {x + d * 0.5f, cy};
        ImGui::SetCursorScreenPos({c.x - d * 0.5f, c.y - d * 0.5f});
        const bool custom = ImGui::InvisibleButton("##custom", {d, d});
        const int segments = 24;
        for (int i = 0; i < segments; ++i)
        {
            const float a0 = i / float(segments) * 6.2831853f, a1 = (i + 1) / float(segments) * 6.2831853f + 0.02f;
            dl->PathArcTo(c, d * 0.5f - 2.f, a0, a1, 4);
            dl->PathStroke(Fade(HsvToU32(i / float(segments), 0.8f, 1.f)), 0, 4.f);
        }
        dl->AddCircleFilled(c, d * 0.5f - 5.5f, Fade(s.color | 0xFF000000), 20);
        if (open || !isPreset) ring(c, open ? A1() : kT1);
        if (custom)
        {
            if (open) s_picker = nullptr;
            else
            {
                s_picker = &s;
                s_pickerModule = s_editing;
                SyncPickerFrom(s);
                FormatHex(s);
            }
        }
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy({width, h});

        if (s_picker == &s) ColorPickerPanel(s, width);
        ImGui::PopID();
    }
}
