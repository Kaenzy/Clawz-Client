#pragma once
// What the shared code (shared/src) needs to know about this version.
#define CLIENT_VERSION "1.1.5" // game version
// One physical click can reach the menu twice (several input sources): a second flip of the same switch is ignored.
#define CLAWZ_DUPLICATE_CLICKS 1
// 1 = world labels go on their own layer under the game's HUD (Module::OnWorldOverlay), 0 = on the overlay.
#define CLAWZ_WORLD_LAYER 1

inline constexpr float kZoomSpeed = 5.f;      // default of Zoom's "Animation speed"
inline constexpr float kHatDrop = 0.f;        // China Hat: in-game head top below the preview doll's (blocks)
inline constexpr float kHatSaturation = 0.65f; // China Hat: rainbow
inline constexpr const char* kNoSkinHint = "Not in a world: Steve"; // preview without the player's skin
