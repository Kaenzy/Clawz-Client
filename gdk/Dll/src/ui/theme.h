#pragma once
#include "imgui.h"

// Shared look for the menu and HUD modules (implemented in menu.cpp).
namespace Theme
{
    ImFont* Regular();
    ImFont* Semi();
    ImFont* Title();
    ImFont* Icon();
    ImFont* Mono();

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
    int ActionCard(const char* id, const char* title, const char* desc, const char* primary, const char* secondary, float width);
}
