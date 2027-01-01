#pragma once
// What the shared code (shared/src) needs to know about this version.
#include "gameversion.h" // CLIENT_VERSION, CLIENT_BUILD: the game version
// One physical click can reach the menu twice (several input sources): a second flip of the same switch is ignored.
#define CLAWZ_DUPLICATE_CLICKS 0
// 1 = world labels go on their own layer under the game's HUD (Module::OnWorldOverlay), 0 = on the overlay.
#define CLAWZ_WORLD_LAYER 0
// 1 = Settings has the choice of the DirectX version (graphicsapi.h).
#define CLAWZ_GRAPHICS_API 1
#define CLAWZ_HUD_PLACES 1 // Settings -> HUD Visibility
#define CLAWZ_CROSSHAIR_EDITOR 1 // Custom Crosshair -> Edit crosshair

inline constexpr float kZoomSpeed = 3.f;      // default of Zoom's "Animation speed"
inline constexpr float kHatDrop = 0.2f;        // China Hat: in-game head top below the preview doll's (blocks)
inline constexpr float kHatSaturation = 0.9f; // China Hat: rainbow
inline constexpr const char* kNoSkinHint = "Plain model"; // preview without the player's skin
