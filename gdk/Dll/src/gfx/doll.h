#pragma once
#include <d3d11.h>
#include <memory>
#include "imgui.h"
#include "skinmodel.h"

// Player model for the menu previews: any skin with its own 3D geometry (game/skinmodel.h), both skin layers.
// Drawn with a depth buffer into a texture that goes into the ImGui draw list like an image.
namespace Doll
{
    void Init(ID3D11Device* device, ID3D11DeviceContext* context);
    void Release();
    void NewFrame(); // the images of the last frame may be reused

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

    // Skin for a preview model: 0 = yours (re-read when it changes), 1 = Steve, 2 = Alex (the game's textures;
    // a plain skin in flat colors when they can't be read).
    struct Skin
    {
        ImTextureID tex = 0;
        std::shared_ptr<const SkinModel> model;
        bool own = false; // the player's real skin
    };
    Skin PreviewSkin(int model);
#ifdef CLAWZ_DEV
    inline int debugSkin = -1; // clawz.page "skin:<n>": player n of the server's list instead of you
#endif

    // `overlay` = hurt color (alpha = strength), blended over the texture like the game's overlay. Centered in
    // a..b; a normal player is 0.62 of the rect's smaller side tall.
    void Draw(ImDrawList* dl, ImVec2 a, ImVec2 b, const Skin& skin, const Pose& pose, ImU32 overlay);
}
