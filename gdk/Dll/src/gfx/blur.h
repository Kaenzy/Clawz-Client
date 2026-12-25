#pragma once
#include <d3d11.h>

// Motion blur on the finished world image, before the game draws its UI on it (Depth12::SetWorldPass).
//   Camera: directional blur along each pixel's screen motion since the last frame: reprojection with the camera's
//     rotation (and, with depth, translation): a view-space point P was at M*P + t in the previous (shutter-scaled) camera.
//   Natural: the same along one refresh of the monitor, evenly and in linear light, the hand left sharp. The idea is that of
//     the Java mod Natural Motion Blur by ItsPasi (its "Velocity Based"); written from scratch, none of its code is used.
//   Classic: frame accumulation; `keep` = share of the previous image kept per 1/60 s.
namespace MotionBlur
{
    struct CameraParams
    {
        bool natural = false;
        bool useDepth = false;          // include camera translation (needs captured depth)
        float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; // current view -> previous view rotation (row-major)
        float t[3] = {0, 0, 0};                   // ... plus translation (blocks)
        float xScale = 1.f, yScale = 1.f;         // projection scales (cot(fov/2) / aspect, cot(fov/2))
        bool moving = false;            // anything to blur this frame
    };

    void ApplyCamera(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, const CameraParams& p);
    void ApplyClassic(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, float keep, float dt);

    // Draws `image` onto a target of the same size, also a multisampled one.
    void Put(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, ID3D11RenderTargetView* target);

    // Depth of this frame for the cinematic style (null = none): view depth = b / (depth - a).
    void SetDepth(ID3D11ShaderResourceView* depth, float a, float b);

    void Reset();   // forget the trail history so it restarts from the current frame
    void Release(); // free GPU resources (unload)
}

// Motion Blur module (modules/render/motionblur.cpp), Present thread: works out this frame's camera motion;
// false = nothing to blur. CurrentBlurParams() is what it found.
bool PrepareMotionBlur();
const MotionBlur::CameraParams& CurrentBlurParams();
