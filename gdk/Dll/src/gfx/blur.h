#pragma once
#include <atomic>
#include <d3d11.h>

// Motion blur on the finished world image, before the game draws its UI on it (Depth12::SetWorldPass).
//   Camera: directional blur along each pixel's screen motion since the last frame: reprojection with the camera's
//     rotation (and, with depth, translation): a view-space point P was at M*P + t in the previous (shutter-scaled) camera.
//   Natural: the same along one refresh of the monitor, evenly and in linear light. Works like the Java mod: in third person
//     players, mobs and items stay sharp and leave nothing in the streaks (it blurs before they are drawn; here their boxes and the
//     depth tell which pixels are theirs), in first person walking blurs the world without them, then turning blurs everything but
//     the hand. The idea is that of the Java mod Natural Motion Blur by ItsPasi (its "Velocity Based"); written from scratch, none of its code is used.
//   Classic: frame accumulation; `keep` = share of the previous image kept per 1/60 s.
namespace MotionBlur
{
    constexpr int kMaxActors = 48, kMaxTags = 16;
    struct CameraParams
    {
        bool natural = false;
        bool useDepth = false;          // include camera translation (needs captured depth)
        float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; // current view -> previous view rotation (row-major)
        float t[3] = {0, 0, 0};                   // ... plus translation (blocks)
        float xScale = 1.f, yScale = 1.f;         // projection scales (cot(fov/2) / aspect, cot(fov/2))
        float lastXScale = 1.f, lastYScale = 1.f; // ... of the last frame (natural: zooming blurs too)
        // Natural: m and t are the last frame's motion, the way on the screen is taken `strength` times.
        float strength = 1.f;
        bool thirdPerson = false;
        float axes[9] = {};             // the camera's right, up, forward in the world
        int actors = 0;                 // boxes of players, mobs, items, seen from the camera
        // lo[3]: how much wider than the actor's own box it is
        float lo[kMaxActors][4] = {}, hi[kMaxActors][4] = {};
        // Third person: name tags that stay sharp, on the screen (corners, see NameTags::Corners), your own first.
        int tags = 0;
        bool ownTag = false;
        float tag[kMaxTags][8] = {};
        bool moving = false;            // anything to blur this frame
    };

    void ApplyCamera(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, const CameraParams& p);
    void ApplyClassic(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, float keep, float dt);

    // Color saturation (the Saturation module), in the same place: 1 = off, 0 = grey.
    inline std::atomic<float> saturation = 1.f;
    inline std::atomic<bool> saturateWorldOnly = true; // else the finished frame, HUD included
    void Saturate(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, float amount);

    // Draws `image` onto a target of the same size, also a multisampled one.
    void Put(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, ID3D11RenderTargetView* target);

    // Depth of this frame for the cinematic style (null = none): view depth = b / (depth - a).
    // One picture kept beside the game (PackCover): Hold copies it, PutHeld draws it over `target`, blended by alpha.
    void Hold(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* image);
    void PutHeld(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, ID3D11RenderTargetView* target, float alpha);
    void DropHeld();

    void DebugDepth(); // clawz.page blurdepth: logs depth, distance and mask at some places of the next Natural frame
    // hand: the hand's own depth, when the game cleared the image before drawing it (same samples as depth)
    void SetDepth(ID3D11ShaderResourceView* depth, float a, float b, ID3D11ShaderResourceView* hand = nullptr);

    void Reset();   // forget the trail history so it restarts from the current frame
    void Release(); // free GPU resources (unload)
}

// Motion Blur module (modules/render/motionblur.cpp), Present thread: works out this frame's camera motion;
// false = nothing to blur. CurrentBlurParams() is what it found.
bool PrepareMotionBlur();
const MotionBlur::CameraParams& CurrentBlurParams();
