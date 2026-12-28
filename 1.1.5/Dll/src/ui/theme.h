#pragma once
#include "imgui.h"
#include <vector>

// Shared look for the menu and HUD modules (implemented in menu.cpp).
namespace Theme
{
    ImFont* Regular();
    ImFont* Semi();
    ImFont* Title();
    ImFont* Icon();

    ImU32 Accent(float alpha = 1.f);
    ImU32 Accent2(float alpha = 1.f);

    constexpr ImU32 kHudBg = IM_COL32(13, 13, 19, 215);
    constexpr ImU32 kHudBorder = IM_COL32(255, 255, 255, 16);
    constexpr ImU32 kText = IM_COL32(236, 236, 244, 255);
    constexpr ImU32 kTextDim = IM_COL32(150, 150, 170, 255);

    void CatHead(ImDrawList* dl, ImVec2 center, float size, ImU32 head, ImU32 face); // logo glyph (face = eyes + nose)
    float HudTop();                              // first free y below the watermark
    void FontDensity(float d);                   // rasterize the client fonts at d x (text drawn scaled up stays sharp)
    void Notify(const char* title, bool on);     // toast
    // Look of a HUD pill (ModuleUtil::PillStyle turns a module's style settings into one).
    struct HudPillStyle
    {
        ImU32 background = kHudBg;
        bool border = true;
        ImU32 borderColor = kHudBorder;
        float radius = 8.f, padding = 12.f, height = 30.f;
        bool showLabel = true;
        ImU32 labelColor = 0; // 0 = accent
        ImU32 valueColor = kText;
        bool shadow = false;
    };
    // Small HUD pill: "LABEL value" at pos; returns its size (dl = nullptr only measures).
    ImVec2 HudPill(ImDrawList* dl, ImVec2 pos, const char* label, const char* value);
    ImVec2 HudPill(ImDrawList* dl, ImVec2 pos, const char* label, const char* value, const HudPillStyle& style);

    // Settings-page building blocks for Module::OnSettingsPage (same look as the built-in rows).
    void Section(const char* text);
    bool Button(const char* id, const char* label, unsigned icon, float width);
    // Row with a colored dot, title and description; returns 1 when the row is clicked, 2 when its
    // delete button is clicked (only shown when `deletable`), 3 when its edit button is (`editable`).
    int ListRow(const char* id, const char* title, const char* desc, ImU32 dot, float& hover, float width, bool deletable = true,
                bool editable = false);
    // Row with an image tile (0 = the title's first letter), title, description and small icon buttons
    // on the right (Segoe Fluent code points, 0 = empty slot). Returns -1, 0 = row clicked, i+1 = button i.
    int IconRow(const char* id, ImTextureID icon, const char* title, const char* desc, const unsigned* buttons, int count, bool active,
                float& hover, float width);
    // Accent-outlined card with a primary (and optional secondary) button: 0 = nothing, 1 / 2 = clicked.
    // Rows for settings that are not Module settings (a shader pack's own options). ToggleRow returns true when
    // clicked; ValueRow shows the labels as a segmented control (few short ones) or a slider and returns the index.
    bool ToggleRow(const char* id, const char* title, const char* desc, bool value, float width);
    int ValueRow(const char* id, const char* title, const std::vector<const char*>& labels, int index, float width);
    int ActionCard(const char* id, const char* title, const char* desc, const char* primary, const char* secondary, float width);
}
