// HUD element styles (hudstyle.h): the settings and the drawing.
#include "hudstyle.h"
#include "ui.h"

namespace
{
    std::vector<ModuleUtil::StyledHud*> s_elements;
}

namespace ModuleUtil
{
    namespace
    {
        ImU32 Scaled(ImU32 c, float a) { return Ui::WithAlpha(c, a); }

        // Rounded fill running from one color to the other, left to right.
        void GradientFill(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 from, ImU32 to, float radius)
        {
            const int start = dl->VtxBuffer.Size;
            dl->AddRectFilled(a, b, IM_COL32_WHITE, radius);
            const float w = std::max(b.x - a.x, 1.f);
            for (int i = start; i < dl->VtxBuffer.Size; ++i)
            {
                ImDrawVert& v = dl->VtxBuffer[i];
                const float edge = ((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.f; // the antialiased rim stays soft
                v.col = Scaled(Lerp(from, to, std::clamp((v.pos.x - a.x) / w, 0.f, 1.f)), edge);
            }
        }
    }

    // ---- card
    void CardLook::Add(Module* m, int parent, const Defaults& d)
    {
        module = m;
        first = static_cast<int>(m->settings.size());
        const int f = first;
        auto add = [&](Setting s) -> Setting& {
            if (parent >= 0 && s.parent < 0) s.Under(parent);
            m->settings.push_back(std::move(s.In("BACKGROUND")));
            return m->settings.back();
        };
        add(Setting::MakeChoice("Fill", 0, {"Solid", "Gradient", "None"}));
        add(Setting::MakeColor("Background color", d.color, true).Unless(f + kFill, 2));
        add(Setting::MakeColor("Second color", IM_COL32(60, 40, 100, 215), true).Under(f + kFill, 1));
        add(Setting::MakeToggle("Border", true));
        add(Setting::MakeColor("Border color", Theme::kHudBorder, true).Under(f + kBorder));
        add(Setting::MakeSlider("Border width", 1.f, 1.f, 4.f, "%.1f px").Under(f + kBorder));
        add(Setting::MakeChoice("Accent bar", 0, {"Off", "Left", "Right", "Top", "Bottom"}));
        add(Setting::MakeChoice("Bar color", 0, {"Accent", "Rainbow", "Text"}).Unless(f + kBar, 0));
        add(Setting::MakeToggle("Drop shadow", d.shadow));
        add(Setting::MakeSlider("Corner radius", d.radius, 0.f, 22.f, "%.0f").Label("Corner radius"));
        if (parent < 0) m->settings.back().In("SHAPE", "Radius");
    }

    void CardLook::Draw(ImDrawList* dl, ImVec2 a, ImVec2 b, float alpha) const
    {
        const float r = std::clamp(Radius(), 0.f, std::min(b.x - a.x, b.y - a.y) * 0.5f);
        if (Get(kShadow).on) Ui::OuterShadow(dl, a, b, r, IM_COL32(0, 0, 0, int(110 * alpha)), 9.f, 3.f);
        const ImU32 color = Scaled(Get(kColor).color, alpha);
        if (Get(kFill).choice == 1) GradientFill(dl, a, b, color, Scaled(Get(kColor2).color, alpha), r);
        else if (Get(kFill).choice == 0 && (color & IM_COL32_A_MASK)) dl->AddRectFilled(a, b, color, r);
        if (const int side = Get(kBar).choice)
        {
            // The bar is the card's own edge, cut out of its rounded shape.
            const float t = 2.5f;
            const ImVec2 ca = {side == 2 ? b.x - t : a.x, side == 4 ? b.y - t : a.y}, cb = {side == 1 ? a.x + t : b.x, side == 3 ? a.y + t : b.y};
            const int mode = Get(kBarColor).choice;
            dl->PushClipRect(ca, cb, true);
            if (mode == 1) GradientFill(dl, a, b, Rainbow(Now() * 0.25f, alpha), Rainbow(Now() * 0.25f + 0.35f, alpha), r);
            else dl->AddRectFilled(a, b, mode == 0 ? Theme::Accent(alpha) : Scaled(Theme::kText, alpha), r);
            dl->PopClipRect();
        }
        const ImU32 border = Scaled(Get(kBorderColor).color, alpha);
        if (Get(kBorder).on && (border & IM_COL32_A_MASK)) dl->AddRect(a, b, border, r, 0, Get(kBorderWidth).value);
    }

    // ---- text
    void TextLook::Add(Module* m)
    {
        module = m;
        first = static_cast<int>(m->settings.size());
        const int f = first;
        auto& s = m->settings;
        s.push_back(Setting::MakeSlider("Padding", 12.f, 4.f, 28.f, "%.0f").In("SHAPE", "Padding"));
        s.push_back(Setting::MakeSlider("Height", 30.f, 18.f, 48.f, "%.0f").In("SHAPE", "Height"));
        s.push_back(Setting::MakeSlider("Min width", 0.f, 0.f, 240.f, "%.0f").In("SHAPE", "Min width"));
        s.push_back(Setting::MakeSlider("Text size", 100.f, 70.f, 150.f, "%.0f%%").In("SHAPE", "Text size"));
        s.push_back(Setting::MakeToggle("Show label", true).In("TEXT"));
        s.push_back(Setting::MakeChoice("Label position", 0, {"Left", "Right", "Above"}).In("TEXT").Under(f + kLabel));
        s.push_back(Setting::MakeChoice("Label color", 0, {"Accent", "Custom", "Rainbow"}).In("TEXT").Under(f + kLabel));
        s.push_back(Setting::MakeColor("Custom label color", IM_COL32(255, 255, 255, 255)).In("TEXT").Under(f + kLabelColor, 1).Label("Color"));
        s.push_back(Setting::MakeChoice("Text color mode", 0, {"Custom", "Accent", "Rainbow"}).In("TEXT").Label("Text color"));
        s.push_back(Setting::MakeColor("Text color", Theme::kText).In("TEXT").Under(f + kMode, 0).Label("Color"));
        s.push_back(Setting::MakeChoice("Font", 0, {"Semibold", "Regular", "Mono"}).In("TEXT"));
        s.push_back(Setting::MakeChoice("Brackets", 0, {"None", "[ ]", "( )", "< >"}).In("TEXT"));
        s.push_back(Setting::MakeToggle("Text shadow", false).In("TEXT"));
    }
    ImFont* TextLook::Font() const
    {
        const int f = Get(kFont).choice;
        return f == 1 ? Ui::s_fontRegular : f == 2 ? Ui::s_fontMono : Ui::s_fontSemi;
    }
    ImU32 TextLook::LabelColor() const
    {
        const int mode = Get(kLabelColor).choice;
        return mode == 0 ? Theme::Accent() : mode == 1 ? Get(kLabelCustom).color : Rainbow(Now() * 0.2f);
    }
    ImU32 TextLook::ValueColor() const
    {
        const int mode = Get(kMode).choice;
        return mode == 0 ? Get(kColor).color : mode == 1 ? Theme::Accent() : Rainbow(Now() * 0.2f + 0.15f);
    }

    void RatingLook::Add(Module* m, int parent)
    {
        module = m;
        first = static_cast<int>(m->settings.size());
        m->settings.push_back(Setting::MakeColor("Good color", IM_COL32(110, 220, 130, 255)).Under(parent).Label("Good"));
        m->settings.push_back(Setting::MakeColor("Okay color", IM_COL32(240, 200, 90, 255)).Under(parent).Label("Okay"));
        m->settings.push_back(Setting::MakeColor("Bad color", IM_COL32(240, 100, 100, 255)).Under(parent).Label("Bad"));
    }

    // ---- preview
    PreviewFit::PreviewFit(ImDrawList* drawList) : dl(drawList), boxMin(dl->GetClipRectMin()), boxMax(dl->GetClipRectMax())
    {
        dl->PushClipRect({-16000.f, -16000.f}, {16000.f, 16000.f});
        firstVertex = dl->VtxBuffer.Size;
        firstCommand = dl->CmdBuffer.Size - 1; // the one with the clip rect just set
    }

    void PreviewFit::Place(ImVec2 from, ImVec2 to, float scale)
    {
        for (int i = firstVertex; i < dl->VtxBuffer.Size; ++i)
        {
            ImVec2& v = dl->VtxBuffer[i].pos;
            v = {to.x + (v.x - from.x) * scale, to.y + (v.y - from.y) * scale};
        }
        for (int i = firstCommand; i < dl->CmdBuffer.Size; ++i)
        {
            ImVec4& c = dl->CmdBuffer[i].ClipRect; // the element's own ones move along
            c = {std::max(to.x + (c.x - from.x) * scale, boxMin.x), std::max(to.y + (c.y - from.y) * scale, boxMin.y),
                 std::min(to.x + (c.z - from.x) * scale, boxMax.x), std::min(to.y + (c.w - from.y) * scale, boxMax.y)};
            c.z = std::max(c.z, c.x), c.w = std::max(c.w, c.y); // scrolled out of sight: empty
        }
        dl->PopClipRect();
    }

    // ---- element
    StyledHud::StyledHud(const char* name, const char* description, Category category) : Module(name, description, category)
    {
        s_elements.push_back(this);
    }
    StyledHud::~StyledHud() { std::erase(s_elements, this); }

    void StyledHud::OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int, const PreviewInput&)
    {
        // Drawn where last frame's size puts it, then its vertices are centred on the size it really has (and
        // shrunk when the box is too small for it).
        const ImVec2 center = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
        const ImVec2 at = {std::round(center.x - m_previewSize.x * 0.5f), std::round(center.y - m_previewSize.y * 0.5f)};
        PreviewFit fit(dl);
        const ImVec2 size = OnHud(dl, at, true);
        const float scale = std::min({1.f, (b.x - a.x - 24.f) / std::max(size.x, 1.f), (b.y - a.y - 44.f) / std::max(size.y, 1.f)});
        const ImVec2 real = {std::round(center.x - size.x * scale * 0.5f), std::round(center.y - size.y * scale * 0.5f)};
        fit.Place(at, real, scale);
        m_previewSize = size;
    }

    void StyledHud::OnSettingsPage(float width)
    {
        if (card.first < 0) return;
        ImGui::Dummy({0, 2});
        if (Theme::Button("##copylook", m_copied > 0.f ? "Done" : "Use this look on every HUD element", 0xE790 /* color */, width))
        {
            for (StyledHud* e : s_elements)
            {
                if (e == this) continue;
                auto copy = [](Setting& to, const Setting& from) { to.on = from.on, to.value = from.value, to.choice = from.choice, to.color = from.color; };
                if (e->card.first >= 0)
                    for (int i = 0; i < CardLook::kCount; ++i) copy(e->settings[e->card.first + i], card.Get(i));
                if (text.first >= 0 && e->text.first >= 0)
                    for (int i = 0; i < TextLook::kCount; ++i)
                        if (i != TextLook::kMinWidth && i != TextLook::kLabel) copy(e->settings[e->text.first + i], text.Get(i));
            }
            m_copied = 1.5f;
        }
        m_copied = std::max(m_copied - ImGui::GetIO().DeltaTime, 0.f);
    }

    ImVec2 StyledHud::Parts(ImDrawList* dl, ImVec2 pos, const HudPart* parts, int count, bool vertical, float alpha, float pop) const
    {
        // Sizes follow the height: at 30 px the label is 12 px, the value 16 px.
        const float h = std::round(text.Get(TextLook::kHeight).value), k = h / 30.f, pad = std::round(text.Get(TextLook::kPadding).value);
        const float ts = text.Get(TextLook::kSize).value / 100.f, labelSize = std::round(12.f * k * ts), valueSize = std::round(16.f * k * ts);
        const int position = text.Get(TextLook::kLabelPos).choice;
        const bool labels = text.Get(TextLook::kLabel).on, above = position == 2;
        const float gap = std::round((count > 1 ? 6.f : 10.f) * k * ts), between = std::round(16.f * k * ts);
        ImFont* font = text.Font();
        const int bracket = text.Get(TextLook::kBrackets).choice;
        static const char* kOpen[] = {"", "[", "(", "<"};
        static const char* kClose[] = {"", "]", ")", ">"};
        const float bracketW = bracket ? font->CalcTextSizeA(valueSize, FLT_MAX, 0, kOpen[bracket]).x + std::round(4.f * k) : 0.f;

        // One line high, two with the label above; below each other: a bit tighter.
        const float lineH = above && labels ? std::max(h, std::round(labelSize + valueSize + 12.f * k)) : h;
        const float rowH = vertical ? std::round(lineH * 0.74f) : lineH, padY = vertical ? std::round((lineH - rowH) * 0.5f) + 2.f : 0.f;
        constexpr int kMax = 12;
        ImVec2 ls[kMax], vs[kMax];
        float w[kMax], total = 0.f, labelW = 0.f;
        count = std::min(count, kMax);
        for (int i = 0; i < count; ++i)
        {
            const bool label = labels && parts[i].label && *parts[i].label;
            ls[i] = label ? font->CalcTextSizeA(labelSize, FLT_MAX, 0, parts[i].label) : ImVec2{};
            vs[i] = font->CalcTextSizeA(valueSize, FLT_MAX, 0, parts[i].value);
            labelW = std::max(labelW, ls[i].x);
        }
        for (int i = 0; i < count; ++i)
        {
            const float lw = vertical && position == 0 ? labelW : ls[i].x; // a column of values lines up
            w[i] = above ? std::max(ls[i].x, vs[i].x) : (lw > 0.f ? lw + gap : 0.f) + vs[i].x;
            total = vertical ? std::max(total, w[i]) : total + w[i] + (i ? between : 0.f);
        }
        const float inner = total + bracketW * 2.f;
        const ImVec2 size = {std::max(pad * 2.f + inner, std::round(text.Get(TextLook::kMinWidth).value)), vertical ? rowH * count + padY * 2.f : lineH};
        card.Draw(dl, pos, pos + size, alpha);

        const bool shadow = text.Get(TextLook::kShadow).on;
        const ImU32 labelColor = text.LabelColor(), valueColor = text.ValueColor();
        auto put = [&](float fs, ImVec2 p, ImU32 c, const char* s) {
            p = {std::round(p.x), std::round(p.y)};
            if (shadow) dl->AddText(font, fs, {p.x + 1.f, p.y + 1.f}, IM_COL32(0, 0, 0, int(170 * alpha)), s);
            dl->AddText(font, fs, p, Scaled(c, alpha), s);
        };
        const float left = pos.x + (size.x - inner) * 0.5f;
        if (bracket)
        {
            const float by = pos.y + (size.y - font->CalcTextSizeA(valueSize, FLT_MAX, 0, "[").y) * 0.5f;
            put(valueSize, {left, by}, labelColor, kOpen[bracket]);
            put(valueSize, {left + inner - bracketW + std::round(4.f * k), by}, labelColor, kClose[bracket]);
        }
        float x = left + bracketW, y = pos.y + padY;
        for (int i = 0; i < count; ++i)
        {
            float vx, vy = y + (rowH - vs[i].y) * 0.5f;
            const ImU32 color = parts[i].color ? parts[i].color : valueColor;
            if (above && ls[i].x > 0.f)
            {
                const float top = y + (rowH - ls[i].y - vs[i].y) * 0.5f, cx = x + (vertical ? total : w[i]) * 0.5f;
                put(labelSize, {cx - ls[i].x * 0.5f, top + 1.f}, labelColor, parts[i].label);
                vx = cx - vs[i].x * 0.5f, vy = top + ls[i].y;
            }
            else if (position == 1 && ls[i].x > 0.f)
            {
                vx = x;
                put(labelSize, {x + vs[i].x + gap, y + (rowH - ls[i].y) * 0.5f + k}, labelColor, parts[i].label);
            }
            else
            {
                const float lw = vertical && !above ? labelW : ls[i].x;
                if (ls[i].x > 0.f) put(labelSize, {x, y + (rowH - ls[i].y) * 0.5f + k}, labelColor, parts[i].label);
                vx = x + (lw > 0.f && !above ? lw + gap : 0.f);
            }
            if (pop > 0.f)
            {
                const float big = valueSize * (1.f + 0.25f * pop);
                const ImVec2 bs = font->CalcTextSizeA(big, FLT_MAX, 0, parts[i].value);
                dl->AddText(font, big, {vx + (vs[i].x - bs.x) * 0.5f, vy + (vs[i].y - bs.y) * 0.5f}, Scaled(color, alpha), parts[i].value);
            }
            else put(valueSize, {vx, vy}, color, parts[i].value);
            if (vertical) y += rowH;
            else
            {
                x += w[i] + between;
            }
        }
        return size;
    }
}
