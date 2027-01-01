#pragma once
#include "imgui.h"
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

enum class Category { Hud, Render, Movement, Player, World, Misc, Count };

struct Setting
{
    enum class Type { Toggle, Slider, Choice, Color, Key };

    const char* name;
    Type type;

    bool on = false;                   // Toggle
    float value = 0, min = 0, max = 1; // Slider
    const char* format = "%.0f";
    int choice = 0;                    // Choice
    std::vector<const char*> choices;
    uint32_t color = 0xFFFFFFFF;       // Color (IM_COL32 layout)
    bool alpha = false;                // Color: picker offers opacity
    int key = 0;                       // Key (virtual-key code, 0 = none)
    bool shownKey = false;             // Key: one of the game's keys to show, not a keybind of ours
    Setting& Shown()
    {
        shownKey = true;
        return *this;
    }

    // Shown only when another setting (index in the same module) is active: a toggle that is on,
    // or a choice equal to parentChoice. Drawn indented under it.
    int parent = -1;
    int parentChoice = -1;
    Setting& Under(int parentIndex, int choice = -1)
    {
        parent = parentIndex;
        parentChoice = choice;
        return *this;
    }

    // Shown unless the choice `parentIndex` is at `choice` ("None").
    bool parentNot = false;
    Setting& Unless(int parentIndex, int choice)
    {
        parentNot = true;
        return Under(parentIndex, choice);
    }

    // Optional grouping: consecutive settings with the same group get one section header, and
    // consecutive sliders of a group share one compact card. `label` is the short in-card name
    // (the full `name` stays the config key).
    const char* group = nullptr;
    const char* label = nullptr;
    Setting& In(const char* groupName, const char* shortLabel = nullptr)
    {
        group = groupName;
        if (shortLabel) label = shortLabel;
        return *this;
    }

    // Shown text: `label` replaces the name (which stays the config key); a description under the
    // title of toggle / choice rows, per choice (or off / on for a toggle) when `descs` is set.
    const char* desc = nullptr;
    std::vector<const char*> descs;
    Setting& Label(const char* text)
    {
        label = text;
        return *this;
    }
    Setting& Desc(const char* text)
    {
        desc = text;
        return *this;
    }
    Setting& Descs(std::initializer_list<const char*> texts)
    {
        descs = texts;
        return *this;
    }
    const char* Title() const { return label ? label : name; }
    const char* Description() const
    {
        const int i = type == Type::Toggle ? (on ? 1 : 0) : choice;
        return i >= 0 && i < static_cast<int>(descs.size()) && descs[i] ? descs[i] : desc;
    }

    float anim = 0.f;  // UI animation state (switch position)
    float hover = 0.f; // UI animation state (row hover)

    static Setting MakeToggle(const char* name, bool on);
    static Setting MakeSlider(const char* name, float value, float min, float max, const char* format);
    static Setting MakeChoice(const char* name, int choice, std::initializer_list<const char*> choices);
    static Setting MakeColor(const char* name, uint32_t color, bool alpha = false);
    static Setting MakeKey(const char* name, int key);
};

// Mouse over a module's preview area (Module::OnPreview).
struct PreviewInput
{
    bool hovered = false, clicked = false; // clicked = released without dragging
    float dragX = 0.f;                     // horizontal drag this frame (pixels)
};

class Module
{
public:
    Module(const char* name, const char* description, Category category)
        : name(name), description(description), category(category) {}
    virtual ~Module() = default;

    const char* name;
    const char* description;
    Category category;

    bool enabled = false;
    bool available = true; // false when the game code it needs was not found
    bool enableWhenFound = false; // switched on (config/user) while unavailable: enabled once Recheck() succeeds
    // Unavailable modules whose game data appears later (options, shader constants: injected while the game
    // was still starting) look again about once a second; true = found now.
    virtual bool Recheck() { return false; }
    int key = 0;           // keybind (virtual-key code, 0 = none)
    int defaultKey = 0;    // key before the config was loaded (loading a saved config resets to it first)
    bool holdKey = false;  // key is held to activate a feature (e.g. zoom) instead of toggling the module
    const char* keyHint = nullptr; // keybind row description override
    unsigned icon = 0;              // Segoe Fluent Icons codepoint on the module card (0 = its tab's icon); set in registry.cpp
    const char* warning = nullptr; // amber tag next to the title on the settings page (e.g. "Experimental · bugs may occur")
    std::vector<Setting> settings;
    std::vector<Setting> defaults; // snapshot taken before the config is loaded (Reset to default)
    void ResetSettings()
    {
        for (size_t i = 0; i < settings.size() && i < defaults.size(); ++i)
        {
            Setting& s = settings[i];
            const Setting& d = defaults[i];
            s.on = d.on;
            s.value = d.value;
            s.choice = d.choice;
            s.color = d.color;
            s.key = d.key;
        }
    }

    bool internal = false; // part of the client: always on, no card; only its settings are used
    bool listed = true; // shown in the on-screen module list when enabled
    bool pinned = false; // shown in the menu's Pinned tab

    // HUD element: drawn at a position the user can drag in the HUD editor.
    bool hud = false;
    float hudX = -1.f, hudY = -1.f; // screen fractions; < 0 = default placement
    bool hudRight = false;          // hudX is the right edge (elements nearer the right side grow leftwards)
    float hudScale = 1.f;           // size set in the HUD editor (OnHud draws at 1, DrawHud scales the vertices)
    ImVec2 hudPos{}, hudSize{};     // where it was drawn last frame, size including hudScale (for the editor)
    // Default placement when not positioned by the user: false = automatic left stack.
    virtual bool DefaultPosition(ImVec2 /*display*/, ImVec2& /*pos*/) { return false; }

    virtual void OnEnable() {}
    virtual void OnDisable() {}
    virtual void OnKey(int /*vk*/) {}             // a key went down in the world, while enabled (no repeats, never while typing)
    virtual void OnFrame() {}                     // every frame while enabled
    // Draw the HUD element at `pos` and return its size. `preview` = HUD editor is open: show sample
    // content when there is no live data (e.g. not in a world).
    virtual ImVec2 OnHud(ImDrawList* /*dl*/, ImVec2 /*pos*/, bool /*preview*/) { return {0, 0}; }
    virtual void OnOverlay(ImDrawList* /*dl*/) {} // free-form drawing (e.g. crosshair)
    // Screen-space drawing on the game's world layer: after the world, under the game's HUD and
    // screens (inventory, chat), like vanilla nametags. Not called if that hook is missing.
    virtual void OnWorldOverlay(ImDrawList* /*dl*/) {}
    virtual void OnWorld() {}                     // queue 3D geometry (World::Triangle/Quad), world pass
    virtual void OnSettingsPage(float /*width*/) {} // extra rows at the end of the module's settings page
    virtual bool SettingsPageFirst() const { return false; } // OnSettingsPage above Enabled/Keybind (the page is mainly its own content)
    virtual bool SettingVisible(int /*index*/) const { return true; } // extra condition beyond Under()
    virtual void AfterSetting(int /*index*/, float /*width*/) {}     // extra rows right after a shown setting
    // Live preview in the dock beside the settings page, drawn into the rect a..b. The dock adds one
    // optional segmented control (PreviewOption: returns its label, fills the choices); the menu keeps
    // and saves the choice per module and passes it as `option`.
    virtual bool HasPreview() const { return false; }
    virtual const char* PreviewOption(std::vector<const char*>& /*choices*/, int& /*defaultChoice*/) { return nullptr; }
    virtual const char* PreviewHint(int /*option*/) { return nullptr; } // small text right of the title
    virtual bool PreviewBackground() const { return true; } // offer the dock's background swatches (false: the preview fills its box)
    virtual void OnPreview(ImDrawList* /*dl*/, ImVec2 /*a*/, ImVec2 /*b*/, int /*option*/, const PreviewInput& /*in*/) {}

    // Keys the module keeps itself, not in a Setting: for the Keybinds window and the "used twice" warning.
    struct ExtraKey
    {
        int* key;
        const char* what;
    };
    virtual void ExtraKeys(std::vector<ExtraKey>& /*out*/) {}

    // Extra saved state beyond the settings (written as "x:key=value" lines in the module's section).
    virtual void WriteExtra(std::string& /*out*/) {}
    virtual void ReadExtra(const char* /*key*/, const char* /*value*/) {}

    Setting& S(int i) { return settings[i]; }

    // UI animation state.
    float switchAnim = 0.f;
    float hoverAnim = 0.f;
    float gearAnim = 0.f;
    float pinAnim = 0.f;
    float rippleT = 1.f;
    float rippleX = 0.f, rippleY = 0.f;
};

// A module that applies a byte patch to game code while enabled.
class PatchModule : public Module
{
public:
    PatchModule(const char* name, const char* description, Category category, const char* signature, int offset,
                std::vector<uint8_t> original, std::vector<uint8_t> patched);
    void OnEnable() override;
    void OnDisable() override;

    const char* signature;
    int offset;
    std::vector<uint8_t> original, patched;
    uint8_t* address = nullptr;
};

namespace Modules
{
    void Init();
    void Shutdown();
    void DisableAll(); // unload, on the Present thread: every module puts the game back as it was
    std::vector<Module*>& All();
    void SetEnabled(Module& m, bool on);
    void OnKey(int vk);  // render thread: keybind pressed
    void Frame();        // render thread: per-frame logic for enabled modules
    void DrawHud(bool preview); // render thread: HUD elements + overlays
    void DrawWorld();                      // render thread, with the world: OnWorld
    void DrawWorldOverlay(ImDrawList* dl); // render thread, game UI stage start: OnWorldOverlay
    bool WorldOverlayActive();             // the world layer was drawn last frame (else draw on the overlay)
    const char* CategoryName(Category c);
    // Screen rect (x0, y0, x1, y1) another element covers this frame (Custom Chat's open history): HUD
    // elements overlapping it are not drawn, except its owner. Empty = none.
    inline ImVec4 hudCover{};
    inline Module* hudCoverOwner = nullptr;

    // Supplied by each version (registry.cpp).
    void EngineFrame();    // after every module's OnFrame
    void EngineShutdown(); // after the modules are gone
    float HudAlpha(const Module& m); // how visible m's HUD element and overlay are now, 0 = not drawn (main menu, game screens)

    // Memory helpers shared by modules.
    uint8_t* FindPattern(const char* signature);
    void WriteBytes(uint8_t* at, const std::vector<uint8_t>& bytes);
}

// All modules in menu order (modules/registry.cpp); installs their hooks.
std::vector<Module*> CreateAllModules();
