#pragma once
// Internal to the menu (ui/*.cpp): theme tokens, shared UI state and the building blocks the
// pieces use from each other. The public surface is menu.h (Menu::) and theme.h (Theme::).
#include "menu.h"
#include "config.h"
#include "modules.h"
#include "state.h"
#include "theme.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace Ui
{
    // ---------------------------------------------------------------- theme
    // A theme only swaps the accent set: accent, a lighter second accent (gradients in the HUD) and
    // "ink", the dark text/glyph color drawn on top of a filled accent.
    struct AccentSet { ImU32 a, b, ink; const char* name; };
    inline const AccentSet kAccents[] = {
        {IM_COL32(163, 135, 255, 255), IM_COL32(201, 166, 255, 255), IM_COL32(18, 13, 36, 255), "Violet"},
        {IM_COL32(98, 200, 255, 255), IM_COL32(163, 224, 255, 255), IM_COL32(4, 25, 42, 255), "Glacier"},
        {IM_COL32(69, 221, 160, 255), IM_COL32(142, 240, 198, 255), IM_COL32(4, 36, 26, 255), "Jade"},
        {IM_COL32(190, 232, 92, 255), IM_COL32(220, 245, 150, 255), IM_COL32(24, 34, 4, 255), "Lime"},
        {IM_COL32(255, 138, 87, 255), IM_COL32(255, 176, 122, 255), IM_COL32(42, 15, 4, 255), "Ember"},
        {IM_COL32(255, 111, 154, 255), IM_COL32(255, 163, 191, 255), IM_COL32(42, 6, 20, 255), "Rose"},
        {IM_COL32(255, 200, 87, 255), IM_COL32(255, 222, 150, 255), IM_COL32(40, 26, 2, 255), "Gold"},
        {IM_COL32(226, 226, 236, 255), IM_COL32(176, 176, 192, 255), IM_COL32(18, 18, 24, 255), "Mono"},
    };
    inline int s_accentIdx = 0;

    // Surfaces from the back (bg0) to the front (s4), lines, text (t1 brightest), the switch-off track.
    inline const ImU32 kBg0 = IM_COL32(11, 11, 16, 255);
    inline const ImU32 kS1 = IM_COL32(15, 15, 21, 224); // the panel: glass over the blurred game
    inline const ImU32 kS2 = IM_COL32(21, 21, 29, 255);
    inline const ImU32 kS3 = IM_COL32(27, 27, 37, 255);
    inline const ImU32 kS4 = IM_COL32(35, 35, 47, 255);
    inline const ImU32 kLine = IM_COL32(255, 255, 255, 18);
    inline const ImU32 kLine2 = IM_COL32(255, 255, 255, 33);
    inline const ImU32 kT1 = IM_COL32(243, 243, 248, 255);
    inline const ImU32 kT2 = IM_COL32(169, 169, 189, 255);
    inline const ImU32 kT3 = IM_COL32(140, 140, 163, 255);
    inline const ImU32 kOff = IM_COL32(42, 42, 55, 255);
    inline const ImU32 kKnobOff = IM_COL32(201, 201, 214, 255);
    inline const ImU32 kDanger = IM_COL32(240, 96, 110, 255);
    inline const ImU32 kAmber = IM_COL32(245, 182, 66, 255);
    // Older names still used around the UI.
    inline const ImU32 kText = kT1, kTextDim = kT3, kCard = kS2, kCardHover = kS3, kPanel = kBg0;

    // Panel layout: sidebar | module grid | inspector. The panel shrinks with small game windows.
    inline const ImVec2 kPanelMax = {1120, 660}, kPanelMin = {920, 540};
    inline const float kSidebarW = 200.f, kInspectorW = 336.f, kRadius = 18.f;
    inline ImVec2 s_panelSize = kPanelMax;

    // Shared row metrics.
    constexpr float kSwitchW = 36.f, kSwitchH = 20.f, kSmallSwitchW = 32.f, kSmallSwitchH = 18.f;
    constexpr float kCardH = 64.f, kGridGap = 8.f;

    inline ImFont *s_fontRegular, *s_fontMedium, *s_fontSemi, *s_fontTitle, *s_fontMono, *s_fontIcon, *s_fontIconBig;

    // Segoe Fluent Icons code points, in Category order: HUD, Render, Movement, Player, World.
    inline const unsigned kCategoryIcons[] = {0xE9D9, 0xE890, 0xE805, 0xE77B, 0xE909, 0xEA86}; // Misc = puzzle piece
    // s_tab values after the categories.
    inline const int kSettingsTab = static_cast<int>(Category::Count), kPinnedTab = kSettingsTab + 1, kConfigsTab = kSettingsTab + 2;
    inline const unsigned kIconPin = 0xE718, kIconPinned = 0xE840;
    inline const unsigned kIconSettings = 0xE713, kIconSearch = 0xE721, kIconPower = 0xE7E8, kIconCheck = 0xE8FB,
                          kIconBell = 0xEA8F, kIconColor = 0xE790, kIconDownload = 0xE896, kIconConfigs = 0xE81E;

    // A code point as UTF-8, for drawing icon glyphs.
    struct Glyph
    {
        char s[5] = {};
        explicit Glyph(unsigned cp)
        {
            if (cp < 0x800) { s[0] = char(0xC0 | (cp >> 6)); s[1] = char(0x80 | (cp & 0x3F)); }
            else { s[0] = char(0xE0 | (cp >> 12)); s[1] = char(0x80 | ((cp >> 6) & 0x3F)); s[2] = char(0x80 | (cp & 0x3F)); }
        }
    };

    // ---------------------------------------------------------------- state
    inline float s_time = 0.f;
    inline float s_openT = 0.f;
    inline int s_tab = static_cast<int>(Category::Hud);
    inline Module* s_editing = nullptr; // module shown in the inspector (selected card)
    inline bool s_hudEdit = false;      // HUD editor open (menu panel hidden, HUD elements draggable)
    inline float s_hudEditT = 0.f;
    inline Module* s_dragging = nullptr;
    inline Module* s_hudSelected = nullptr; // HUD editor: clicked element (mini toolbar, arrow keys)
    inline Module* s_hudResizing = nullptr;
    inline bool s_hudSnap = true;
    inline ImVec2 s_dragOffset{};
    inline int* s_bindTarget = nullptr; // what a captured key binds: a module/setting key, or null = menu key
    inline float s_tabT = 1.f;          // module grid fade-in after a tab change
    inline float s_inspectT = 1.f;      // inspector fade-in after a selection change
    inline float s_indicatorY = -1.f;
    inline float s_tabHover[10] = {};
    inline char s_search[64] = {};
    inline float s_searchFocus = 0.f;
    inline bool s_focusSearch = false; // "/" pressed: focus the search field this frame
    inline bool s_onlyEnabled = false; // module grid filter
    inline bool s_showParticles = false, s_showToasts = true, s_backdropBlur = true;
    inline float s_debugScroll = -1.f; // debug aid: scroll the page to this y once
    struct RowAnim { float sw = 0, hover = 0; };
    inline RowAnim s_rowAnim[8];

    // Color picker (one open at a time, colorpicker.cpp).
    inline Setting* s_picker = nullptr;
    inline Module* s_pickerModule = nullptr;

    // Inspector preview (preview.cpp): background choice and each module's option, saved in the config.
    inline int s_previewBg = 0;

    // Settings tab: where a module's settings open (0 side panel next to the grid, 1 window over the
    // panel) and the menu size (kMenuScales).
    inline int s_settingsLayout = 0, s_menuSize = 1;
    inline constexpr float kMenuScales[] = {0.88f, 1.f, 1.12f};
    inline bool s_keybindsOpen = false; // Settings -> Keybinds window over the panel
    inline bool s_visibilityOpen = false; // the same for HUD Visibility (GDK)
    inline bool s_crosshairOpen = false; // Custom Crosshair's pixel editor (GDK)
    inline Module* s_visibilityModule = nullptr; // its unfolded element
    inline bool s_moduleWindow = false; // classic layout: the selected module's page is open (preview in the dock)
    inline float s_moduleWindowT = 0.f;
    // The chosen menu size, smaller when the game's picture has no room for the panel (low resolutions).
    inline float MenuScale()
    {
        const float want = kMenuScales[std::clamp(s_menuSize, 0, 2)];
        const ImVec2 d = ImGui::GetIO().DisplaySize;
        if (d.x <= 0.f || d.y <= 0.f) return want;
        return std::clamp(std::min((d.x - 16.f) / kPanelMin.x, (d.y - 16.f) / kPanelMin.y), 0.4f, want);
    }
    inline ImVec4 s_panelClip{}; // the area the panel was drawn into, as shown (tests)
    inline std::map<std::string, int> s_previewOption;

    // ---------------------------------------------------------------- draw helpers (draw.cpp)
    float Approach(float v, float target, float speed);
    float Damp(float v, float target, float rate);
    float EaseOutCubic(float t);
    float EaseInCubic(float t);
    float EaseOutBack(float t);
    ImU32 WithAlpha(ImU32 c, float a);
    ImU32 Fade(ImU32 c); // times the current style alpha (panel open / tab fade)
    ImU32 Mix(ImU32 a, ImU32 b, float t);
    ImU32 A1(float alpha = 1.f); // accent colors
    ImU32 A2(float alpha = 1.f);
    ImU32 Ink(); // text on a filled accent
    ImU32 AccentWave(float phase);
    ImVec2 TextSize(ImFont* f, float size, const char* text);
    bool ContainsNoCase(const char* haystack, const char* needle);
    void GradientText(ImDrawList* dl, ImFont* f, float size, ImVec2 pos, const char* text, ImU32 c0, ImU32 c1, float alpha);
    void ScaleVerts(ImDrawList* dl, int start, ImVec2 center, float scale);
    void SetFontDensity(float d);
    void FadeVerts(ImDrawList* dl, int start, float alpha);
    void CatHead(ImDrawList* dl, ImVec2 c, float s, ImU32 head, ImU32 face); // the logo glyph (face = eyes + nose)
    void Shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImU32 color, int layers, float spread);
    // Soft shadow drawn only outside the rounded rect (rings), so it doesn't darken a translucent panel.
    void OuterShadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImU32 color, float spread, float offsetY);
    void Switch(ImDrawList* dl, ImVec2 p, float t, bool compact = false, float hover = 0.f);
    void KeyName(int vk, char* out, int len);
    void TextEllipsis(ImDrawList* dl, ImFont* f, float size, ImVec2 pos, ImU32 col, const char* text, float maxW);
    // Wrapped text; returns its height. `maxLines` > 0 ends the last line in an ellipsis.
    float TextWrapped(ImDrawList* dl, ImFont* f, float size, ImVec2 pos, ImU32 col, const char* text, float width, float lineH, int maxLines = 0);
    float WrappedHeight(ImFont* f, float size, const char* text, float width, float lineH, int maxLines = 0);
    // Letter-spaced uppercase label (mono): section headers, the category line.
    void Caps(ImDrawList* dl, ImVec2 pos, ImU32 col, const char* text, float size = 11.f, float spacing = 1.5f);
    float CapsWidth(const char* text, float size = 11.f, float spacing = 1.5f);
    // Keyboard-key chip ("Right Shift", "/"): mono text in a thin outlined box; returns its size.
    ImVec2 Kbd(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 textCol, float size = 11.f, ImU32 border = 0);
    ImVec2 KbdSize(const char* text, float size = 11.f);
    void IconText(ImDrawList* dl, ImVec2 center, unsigned icon, float size, ImU32 col); // glyph centered on its drawn shape

    // Shade everything drawn by `draw` with a horizontal gradient (alpha preserved).
    template <class F>
    void Gradient(ImDrawList* dl, ImVec2 p0, ImVec2 p1, ImU32 c0, ImU32 c1, F&& draw)
    {
        int start = dl->VtxBuffer.Size;
        draw();
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, start, dl->VtxBuffer.Size, p0, p1, c0, c1);
    }

    // ---------------------------------------------------------------- effects (effects.cpp)
    void Notify(const char* title, bool on);                                         // module toast
    void NotifyInfo(const char* title, const char* sub, unsigned icon, float duration); // always shown
    void DrawBackdrop(float a);
    void DrawToasts();

    // ---------------------------------------------------------------- widgets (widgets.cpp)
    // Settings rows are flat (label + control, a faint highlight on hover) so they fit the narrow
    // inspector; list rows (configs, packs, waypoints) are cards.
    struct Row
    {
        ImDrawList* dl;
        ImVec2 p, q;
        float mid;
        bool clicked, hovered;
    };
    // `interactive` = the whole row is one button. Rows with their own inner control (slider) pass
    // false: overlapping ImGui items would give the hover to the row and the control never activates.
    Row BeginRow(const char* id, float width, float& hover, float height, bool interactive = true, bool card = false);
    void RowText(const Row& r, const char* title, const char* desc, float rightLimit, float centerY);
    bool SwitchRow(const char* id, const char* title, const char* desc, bool value, float& sw, float& hover, float width);
    void SettingRow(int idx, const char* title, const char* desc, bool& value, float width);
    // `warning` (e.g. "Also bound to Zoom") replaces the description, in amber.
    void KeyRow(const char* id, const char* title, const char* desc, int& key, float& hover, float width, const char* warning = nullptr);
    void SliderRow(Setting& s, float width);
    void ChoiceRow(Setting& s, float width);
    int ChoiceLine(const char* id, const char* label, const char* desc, const std::vector<const char*>& items, int selected, float width);
    // The same on one line: name on the left, `choicesW` wide choices on the right; returns the clicked one or -1.
    int ChoiceInline(const char* id, const char* label, const std::vector<const char*>& items, int selected, float indent, float width, float choicesW);
    // Segmented control across `width`; returns the clicked index or -1. Wraps into rows when crowded.
    int Segmented(const char* id, const std::vector<const char*>& items, int selected, float width, float height = 28.f);
    void SliderGroupCard(Setting* const* items, int count, float width);
    void SectionLabel(const char* text);
    bool WideButton(const char* id, const char* label, unsigned icon, float width, ImU32 c0, ImU32 c1, bool filled);
    bool GhostButton(const char* id, const char* label, ImVec2 p, ImVec2 size, unsigned icon = 0, bool accent = false, const char* kbd = nullptr);
    bool PillButton(const char* id, const char* label, ImVec2 p, float w, bool primary);
    void ModuleGrid(const std::vector<Module*>& list, float width);
    bool FlipAllowed(const void* what); // false for a repeated flip of the same switch within 300 ms
    void ToggleModule(Module& m);       // menu click: flips m (FlipAllowed) + toast
    void EmptyState(const char* title, const char* sub, float width, unsigned icon = 0); // 0 = the tab's icon
    // Card behind a block of widgets (the wide Settings / Configs pages): Begin, widgets, End.
    void BeginGroup(float width);
    void EndGroup();

    void ColorRow(Setting& s, float width); // colorpicker.cpp

    // ---------------------------------------------------------------- pages, panel, editor, preview
    void ModuleSettings(Module& m, float width); // pages.cpp: the inspector's settings list
    void SettingsPage(float width);
    void ConfigsSection(float width); // configs.cpp
    void DrawPanel(); // panel.cpp
    void TrackDrawList(ImDrawList* dl); // panel.cpp: scaled with the panel (menu size, open animation)
    // keybinds.cpp: another bind on key `vk` than `self` (null = the menu key) -> its name / "Also bound to X".
    const char* KeyConflict(const int* self, int vk);
    const char* KeyConflictText(const int* self, int vk);
    void KeybindsWindow(ImVec2 panelPos, ImVec2 panelSize, float alpha);
    void HudVisibilityWindow(ImVec2 panelPos, ImVec2 panelSize, float alpha); // GDK: visibilitywindow.cpp
    void CrosshairEditorWindow(ImVec2 panelPos, ImVec2 panelSize, float alpha); // GDK: crosshaireditor.cpp
    void CrosshairEditorDebug();
    // A card over the panel with title and close button. False = closed, nothing to draw; else `area` = the room below the
    // title, and EndOverlay ends it. `t` = its open animation. The list scrolls and returns its width.
    bool BeginOverlay(const char* id, const char* title, const char* sub, bool& open, float& t, ImVec2 panelPos, ImVec2 panelSize, float alpha, ImRect& area,
                      ImVec2 size = {540.f, 580.f}); // smaller when the panel is
    void EndOverlay();
    float BeginOverlayList(const ImRect& area);
    void EndOverlayList();
    void WarnKeyConflict(const int* self, int vk); // toast after binding a key that's already used
    void DrawHudEditorBackdrop(); // hudeditor.cpp
    void DrawHudEditor();
    void PreviewBlock(Module& m, float width, float height = 168.f); // preview.cpp: the inspector's live preview
}
