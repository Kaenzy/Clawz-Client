#pragma once
#include "imgui.h"

// Small software-rendered player model for menu previews: the skin's base-layer boxes (head, body,
// arms, legs) as textured ImGui quads, orthographic, back faces culled and boxes depth-sorted.
namespace Doll
{
    struct Pose
    {
        float yaw = -25.f, pitch = 14.f; // view, degrees
        float fall = 0.f;                // death roll 0..1 (vanilla: 90 degrees onto the side)
        float hop = 0.f;                 // knockback lift / push back, model pixels
        float swing = 0.f;               // arm/leg swing, degrees
        float lift = 0.f;                // straight up (jump), model pixels; the shadow stays on the ground
    };

    // The model's projection for drawing things around it (hats, rings on the ground). Model space:
    // pixels, y up, feet at 0, 32 = 1.8 m; the model faces +z. Larger view z = nearer the viewer.
    struct Frame
    {
        ImVec2 c;
        float scale, yaw, pitch, oy, lift;
        ImVec2 Project(float x, float y, float z, float* viewZ = nullptr) const;
        float PixelsPerMetre() const { return 32.f / 1.8f; }
    };
    Frame Layout(ImVec2 a, ImVec2 b, const Pose& pose); // same placement as Draw (pose.fall ignored)

    // `skin`: 64 x skinHeight (64, or 32 for legacy skins), slim = 3 px arms. `overlay` = hurt color
    // (alpha = strength), blended over the texture like the game's overlay. Centered in a..b; the
    // model is 0.62 of the rect's smaller side tall. Returns the screen point just above the head.
    ImVec2 Draw(ImDrawList* dl, ImVec2 a, ImVec2 b, ImTextureID skin, int skinHeight, bool slim, const Pose& pose, ImU32 overlay);

    // Skin for a preview model: 0 = yours (re-read every 2 s; Steve when not in a world), 1 = Steve, 2 = Alex.
    struct Skin
    {
        ImTextureID tex = 0;
        int height = 64;
        bool slim = false, own = false; // own = the player's real skin
    };
    Skin PreviewSkin(int model);
    inline ImVec2 Draw(ImDrawList* dl, ImVec2 a, ImVec2 b, const Skin& skin, const Pose& pose, ImU32 overlay)
    {
        return Draw(dl, a, b, skin.tex, skin.height, skin.slim, pose, overlay);
    }
}
