// Menu drawing helpers: easing, colors, text, shadows, the switch.
#include "ui.h"

namespace Ui
{
    float Approach(float v, float target, float speed)
    {
        float step = ImGui::GetIO().DeltaTime * speed;
        return v < target ? std::min(v + step, target) : std::max(v - step, target);
    }
    float Damp(float v, float target, float rate) { return v + (target - v) * (1.f - std::exp(-rate * ImGui::GetIO().DeltaTime)); }
    float EaseOutCubic(float t) { return 1.f - std::pow(1.f - t, 3.f); }
    float EaseInCubic(float t) { return t * t * t; }
    float EaseOutBack(float t)
    {
        const float c1 = 1.70158f, c3 = c1 + 1.f;
        return 1.f + c3 * std::pow(t - 1.f, 3.f) + c1 * std::pow(t - 1.f, 2.f);
    }

    ImU32 WithAlpha(ImU32 c, float a)
    {
        ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
        v.w *= a;
        return ImGui::ColorConvertFloat4ToU32(v);
    }
    ImU32 Fade(ImU32 c) { return WithAlpha(c, ImGui::GetStyle().Alpha); }
    ImU32 Mix(ImU32 a, ImU32 b, float t)
    {
        ImVec4 x = ImGui::ColorConvertU32ToFloat4(a), y = ImGui::ColorConvertU32ToFloat4(b);
        return ImGui::ColorConvertFloat4ToU32({x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t, x.z + (y.z - x.z) * t,
                                               x.w + (y.w - x.w) * t});
    }
    ImU32 A1(float alpha) { return WithAlpha(kAccents[s_accentIdx].a, alpha); }
    ImU32 A2(float alpha) { return WithAlpha(kAccents[s_accentIdx].b, alpha); }
    ImU32 Ink() { return kAccents[s_accentIdx].ink; }
    ImU32 AccentWave(float phase) { return Mix(A1(), A2(), 0.5f + 0.5f * std::sin(s_time * 2.2f + phase)); }

    ImVec2 TextSize(ImFont* f, float size, const char* text) { return f->CalcTextSizeA(size, FLT_MAX, 0, text); }

    bool ContainsNoCase(const char* haystack, const char* needle)
    {
        for (const char* h = haystack; *h; ++h)
        {
            const char *a = h, *b = needle;
            while (*a && *b && tolower(static_cast<unsigned char>(*a)) == tolower(static_cast<unsigned char>(*b))) ++a, ++b;
            if (!*b) return true;
        }
        return !*needle;
    }

    void GradientText(ImDrawList* dl, ImFont* f, float size, ImVec2 pos, const char* text, ImU32 c0, ImU32 c1, float alpha)
    {
        ImVec2 s = TextSize(f, size, text);
        Gradient(dl, pos, {pos.x + s.x, pos.y}, c0, c1,
                 [&] { dl->AddText(f, size, pos, WithAlpha(IM_COL32_WHITE, alpha), text); });
    }

    // Clawz logo: a minimal cat head (two ears + a wide head) with round dot eyes and a small nose,
    // centered at c, about s wide. `face` colors the eyes and nose.
    void CatHead(ImDrawList* dl, ImVec2 c, float s, ImU32 head, ImU32 face)
    {
        auto P = [&](float x, float y) { return ImVec2(c.x + x * s, c.y + y * s); };
        for (float side : {-1.f, 1.f})
            dl->AddTriangleFilled(P(side * 0.40f, 0.02f), P(side * 0.34f, -0.40f), P(side * 0.06f, -0.17f), head);
        dl->AddEllipseFilled(P(0.f, 0.09f), {0.42f * s, 0.33f * s}, head);
        for (float side : {-1.f, 1.f}) dl->AddCircleFilled(P(side * 0.17f, 0.08f), 0.058f * s, face);
        dl->AddTriangleFilled(P(-0.05f, 0.165f), P(0.05f, 0.165f), P(0.f, 0.215f), face);
    }

    void ScaleVerts(ImDrawList* dl, int start, ImVec2 center, float scale)
    {
        for (int i = start; i < dl->VtxBuffer.Size; ++i)
        {
            ImVec2& p = dl->VtxBuffer[i].pos;
            p = {center.x + (p.x - center.x) * scale, center.y + (p.y - center.y) * scale};
        }
    }

    void FadeVerts(ImDrawList* dl, int start, float a)
    {
        for (int i = start; i < dl->VtxBuffer.Size; ++i)
        {
            ImU32& c = dl->VtxBuffer[i].col;
            c = (c & ~IM_COL32_A_MASK) | (ImU32(((c >> IM_COL32_A_SHIFT) & 0xFF) * a) << IM_COL32_A_SHIFT);
        }
    }

    void OuterShadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImU32 color, float spread, float offsetY)
    {
        // Thin rings growing outward, alpha falling off quadratically. Each ring is offset down a bit
        // more (light from above); the first ring overlaps the edge so there is no gap at the border.
        const int rings = std::max(6, static_cast<int>(spread / 3.f));
        const float step = spread / rings;
        for (int i = 0; i < rings; ++i)
        {
            const float o = step * (i + 0.5f), t = 1.f - (i + 0.5f) / rings, dy = offsetY * (i + 1) / rings;
            dl->AddRect({a.x - o, a.y - o + dy}, {b.x + o, b.y + o + dy}, WithAlpha(color, t * t * 2.2f / rings * 4.f), rounding + o, 0, step + 0.6f);
        }
    }

    void Shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImU32 color, int layers, float spread)
    {
        for (int i = layers; i > 0; --i)
        {
            float o = spread * i / layers;
            float t = 1.f - static_cast<float>(i) / (layers + 1);
            dl->AddRectFilled({a.x - o, a.y - o + o * 0.4f}, {b.x + o, b.y + o + o * 0.4f}, WithAlpha(color, t * t / layers * 2.f),
                              rounding + o);
        }
    }

    // On: accent track with an ink knob; off: dark track with a light grey knob.
    void Switch(ImDrawList* dl, ImVec2 p, float t, bool compact, float hover)
    {
        const float w = compact ? kSmallSwitchW : kSwitchW, h = compact ? kSmallSwitchH : kSwitchH;
        const ImVec2 q = {p.x + w, p.y + h};
        dl->AddRectFilled(p, q, Fade(Mix(Mix(kOff, kS4, hover * 0.6f), A1(), t)), h * 0.5f);
        const float r = h * 0.5f - 3.f;
        const ImVec2 knob = {p.x + 3.f + r + (w - 6.f - r * 2.f) * t, p.y + h * 0.5f};
        dl->AddCircleFilled({knob.x, knob.y + 1.f}, r + 0.5f, Fade(IM_COL32(0, 0, 0, 90)), 24);
        dl->AddCircleFilled(knob, r, Fade(Mix(kKnobOff, Ink(), t)), 24);
    }

    void KeyName(int vk, char* out, int len)
    {
        if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
        {
            snprintf(out, len, "%c", vk); // GetKeyNameText returns some letters in lower case
            return;
        }
        switch (vk)
        {
        case VK_MBUTTON: snprintf(out, len, "Middle Mouse"); return;
        case VK_XBUTTON1: snprintf(out, len, "Mouse 4"); return;
        case VK_XBUTTON2: snprintf(out, len, "Mouse 5"); return;
        case VK_RSHIFT: snprintf(out, len, "Right Shift"); return;
        case VK_LSHIFT: snprintf(out, len, "Left Shift"); return;
        case VK_RCONTROL: snprintf(out, len, "Right Ctrl"); return;
        case VK_LCONTROL: snprintf(out, len, "Left Ctrl"); return;
        case VK_RMENU: snprintf(out, len, "Right Alt"); return;
        case VK_INSERT: snprintf(out, len, "Insert"); return;
        case VK_DELETE: snprintf(out, len, "Delete"); return;
        case VK_HOME: snprintf(out, len, "Home"); return;
        case VK_END: snprintf(out, len, "End"); return;
        }
        // In the keyboard's language; keys like the arrows are "extended", without that they are the numpad's.
        const UINT code = vk == VK_NUMLOCK ? 0xE045 : MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        wchar_t name[48];
        const int n = code ? GetKeyNameTextW(static_cast<LONG>((code & 0xFF) << 16 | (code >> 8 ? 1u << 24 : 0)), name, 48) : 0;
        if (!n || !WideCharToMultiByte(CP_UTF8, 0, name, -1, out, len, nullptr, nullptr)) snprintf(out, len, "Key %d", vk);
    }

    // Word-wrapped lines of `text` within `width` (ImGui's wrap rule), up to maxLines (0 = all).
    static int WrapLines(ImFont* f, float size, const char* text, float width, const char** starts, const char** ends, int cap)
    {
        int n = 0;
        const char* s = text;
        const char* end = text + strlen(text);
        while (s < end && n < cap)
        {
            const char* e = f->CalcWordWrapPosition(size, s, end, width);
            if (e == s) e = s + 1; // a single glyph wider than the line
            const char* nl = static_cast<const char*>(memchr(s, '\n', e - s));
            if (nl) e = nl;
            starts[n] = s, ends[n] = e, ++n;
            s = nl ? nl + 1 : e;
            while (s < end && *s == ' ') ++s;
        }
        return n;
    }

    float WrappedHeight(ImFont* f, float size, const char* text, float width, float lineH, int maxLines)
    {
        if (!text || !*text) return 0.f;
        const char *st[16], *en[16];
        int n = WrapLines(f, size, text, width, st, en, 16);
        if (maxLines > 0) n = std::min(n, maxLines);
        return n * lineH;
    }

    float TextWrapped(ImDrawList* dl, ImFont* f, float size, ImVec2 pos, ImU32 col, const char* text, float width, float lineH, int maxLines)
    {
        if (!text || !*text) return 0.f;
        const char *st[16], *en[16];
        const int total = WrapLines(f, size, text, width, st, en, 16);
        const int n = maxLines > 0 ? std::min(total, maxLines) : total;
        const float offset = (lineH - TextSize(f, size, "A").y) * 0.5f;
        for (int i = 0; i < n; ++i)
        {
            const ImVec2 lp = {pos.x, std::round(pos.y + lineH * i + offset)};
            if (i == n - 1 && n < total) // cut: the rest of the text with an ellipsis
                TextEllipsis(dl, f, size, lp, col, std::string(st[i], st[total - 1] + strlen(st[total - 1])).c_str(), width);
            else dl->AddText(f, size, lp, col, st[i], en[i]);
        }
        return n * lineH;
    }

    // One UTF-8 character at a time (letter-spaced).
    template <class F>
    static void EachChar(const char* text, F&& f)
    {
        for (const char* c = text; *c;)
        {
            unsigned cp = 0;
            const int n = std::max(ImTextCharFromUtf8(&cp, c, nullptr), 1);
            f(c, c + n, c[n] == 0);
            c += n;
        }
    }

    float CapsWidth(const char* text, float size, float spacing)
    {
        float w = 0.f;
        EachChar(text, [&](const char* a, const char* b, bool last) { w += s_fontMono->CalcTextSizeA(size, FLT_MAX, 0, a, b).x + (last ? 0.f : spacing); });
        return w;
    }

    void Caps(ImDrawList* dl, ImVec2 pos, ImU32 col, const char* text, float size, float spacing)
    {
        float x = pos.x;
        EachChar(text, [&](const char* a, const char* b, bool) {
            dl->AddText(s_fontMono, size, {std::round(x), pos.y}, col, a, b);
            x += s_fontMono->CalcTextSizeA(size, FLT_MAX, 0, a, b).x + spacing;
        });
    }

    ImVec2 KbdSize(const char* text, float size)
    {
        const ImVec2 ts = TextSize(s_fontMono, size, text);
        return {std::round(std::max(ts.x + size, size + 7.f)), std::round(size + 7.f)};
    }

    ImVec2 Kbd(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 textCol, float size, ImU32 border)
    {
        const ImVec2 s = KbdSize(text, size), ts = TextSize(s_fontMono, size, text);
        const ImVec2 q = {pos.x + s.x, pos.y + s.y};
        const float r = std::min(5.f, s.y * 0.3f);
        dl->AddRectFilled(pos, q, Fade(IM_COL32(255, 255, 255, 8)), r);
        dl->AddRect(pos, q, Fade(border ? border : kLine2), r);
        // Centre on the capital height (the line box has descender space below, which makes text sit high).
        float y = pos.y + (s.y - ts.y) * 0.5f;
        if (const ImFontGlyph* g = s_fontMono->GetFontBaked(size)->FindGlyph('H')) y = pos.y + s.y * 0.5f - (g->Y0 + g->Y1) * 0.5f;
        dl->AddText(s_fontMono, size, {std::round(pos.x + (s.x - ts.x) * 0.5f), std::round(y)}, textCol, text);
        return s;
    }

    void IconText(ImDrawList* dl, ImVec2 c, unsigned icon, float size, ImU32 col)
    {
        // Centre the glyph's drawn shape (its line box is taller than the icon and off-centre).
        Glyph g(icon);
        if (const ImFontGlyph* fg = s_fontIcon->GetFontBaked(size)->FindGlyph(static_cast<ImWchar>(icon)))
            dl->AddText(s_fontIcon, size, {std::round(c.x - (fg->X0 + fg->X1) * 0.5f), std::round(c.y - (fg->Y0 + fg->Y1) * 0.5f)}, col, g.s);
        else
        {
            const ImVec2 gs = TextSize(s_fontIcon, size, g.s);
            dl->AddText(s_fontIcon, size, {c.x - gs.x * 0.5f, c.y - gs.y * 0.5f}, col, g.s);
        }
    }

    // Draw `text` clipped to `maxW`, ending in an ellipsis when it doesn't fit.
    void TextEllipsis(ImDrawList* dl, ImFont* f, float size, ImVec2 pos, ImU32 col, const char* text, float maxW)
    {
        if (TextSize(f, size, text).x <= maxW)
        {
            dl->AddText(f, size, pos, col, text);
            return;
        }
        const char* ellipsis = "…";
        float ew = TextSize(f, size, ellipsis).x;
        const char* end = text + strlen(text);
        while (end > text && f->CalcTextSizeA(size, FLT_MAX, 0, text, end).x + ew > maxW) --end;
        while (end > text && end[-1] == ' ') --end;
        dl->AddText(f, size, pos, col, text, end);
        dl->AddText(f, size, {pos.x + f->CalcTextSizeA(size, FLT_MAX, 0, text, end).x, pos.y}, col, ellipsis);
    }
    // Glyph raster density for the client fonts: text is baked at the scaled size, so text drawn
    // scaled up (menu size, HUD element size) stays sharp. The viewport scale covers PushFont.
    void SetFontDensity(float d)
    {
        ImGui::GetMainViewport()->FramebufferScale = {d, d};
        ImGui::GetCurrentContext()->CurrentPixelDensity = d;
        for (ImFont* f : {s_fontRegular, s_fontMedium, s_fontSemi, s_fontMono, s_fontIcon, s_fontIconBig})
            if (f) f->CurrentRasterizerDensity = d;
    }
}

void Theme::FontDensity(float d) { Ui::SetFontDensity(d); }
