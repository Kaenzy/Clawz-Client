#pragma once
// Look of the HUD elements: a card (fill, border, accent bar, shadow, corners) and the text on it. Each element
// has its own style settings, shown in the same order and with the same names; "Use this look on every HUD
// element" copies them to the others.
#include "common.h"

namespace ModuleUtil
{
    // The card behind an element. Add() appends the settings, Draw() paints it.
    struct CardLook
    {
        enum { kFill, kColor, kColor2, kBorder, kBorderColor, kBorderWidth, kBar, kBarColor, kShadow, kRadius, kCount };
        Module* module = nullptr;
        int first = -1;
        struct Defaults
        {
            ImU32 color = Theme::kHudBg;
            float radius = 8.f;
            bool shadow = false;
        };
        // parent >= 0: only shown while that toggle is on (an element with its own "Background" switch).
        void Add(Module* m, int parent, const Defaults& defaults);
        void Add(Module* m, int parent = -1) { Add(m, parent, Defaults{}); }
        const Setting& Get(int i) const { return module->settings[first + i]; }
        float Radius() const { return Get(kRadius).value; }
        void Draw(ImDrawList* dl, ImVec2 a, ImVec2 b, float alpha = 1.f) const;
    };

    // Text of a pill: size, font, label, colors.
    struct TextLook
    {
        enum { kPadding, kHeight, kMinWidth, kSize, kLabel, kLabelPos, kLabelColor, kLabelCustom, kMode, kColor, kFont, kBrackets, kShadow, kCount };
        Module* module = nullptr;
        int first = -1;
        void Add(Module* m);
        const Setting& Get(int i) const { return module->settings[first + i]; }
        ImFont* Font() const;
        ImU32 LabelColor() const;
        ImU32 ValueColor() const;
    };

    // Green / yellow / red for the "Color by ..." options, each changeable.
    struct RatingLook
    {
        Module* module = nullptr;
        int first = -1;
        void Add(Module* m, int parent);
        ImU32 Color(int rating) const { return module->settings[first + std::clamp(rating, 0, 2)].color; } // 0 good, 1 ok, 2 bad
    };

    struct HudPart
    {
        const char* label; // nullptr / "" = none
        const char* value;
        ImU32 color = 0;   // of the value; 0 = the style's text color
    };

    // An element drawn into a preview box that is then moved and shrunk to fit. Text outside the clip rect is not
    // built, so it is drawn without one; Place() moves the vertices and clips them to the box again.
    class PreviewFit
    {
    public:
        explicit PreviewFit(ImDrawList* drawList);
        void Place(ImVec2 from, ImVec2 to, float scale); // point `from` lands on `to`

    private:
        ImDrawList* dl;
        ImVec2 boxMin, boxMax;
        int firstVertex, firstCommand;
    };

    // An element with a card, and a live preview of itself in the inspector.
    class StyledHud : public Module
    {
    public:
        StyledHud(const char* name, const char* description, Category category);
        ~StyledHud() override;
        bool HasPreview() const override { return true; }
        const char* PreviewHint(int) override { return "Live style"; }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int, const PreviewInput&) override;
        void OnSettingsPage(float width) override; // "Use this look on every HUD element"

        CardLook card;
        TextLook text; // first < 0: the element has no pill text settings

    protected:
        void AddStyle()
        {
            card.Add(this);
            text.Add(this);
        }
        // "LABEL value" groups on one card, side by side or below each other. `alpha` fades all of it, `pop` 0..1 makes
        // the values swell (a new hit).
        ImVec2 Parts(ImDrawList* dl, ImVec2 pos, const HudPart* parts, int count, bool vertical = false, float alpha = 1.f, float pop = 0.f) const;
        ImVec2 Pill(ImDrawList* dl, ImVec2 pos, const char* label, const char* value, ImU32 color = 0) const
        {
            const HudPart part{label, value, color};
            return Parts(dl, pos, &part, 1);
        }

    private:
        ImVec2 m_previewSize{};
        float m_copied = 0.f;
    };
}
