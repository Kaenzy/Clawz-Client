#pragma once
#include <d3d11.h>

// Motion blur on the finished world image (before the game's HUD and the client UI are drawn).
//   Camera: directional blur along each pixel's screen motion since the last frame.
//     - uniform: one velocity for the whole screen (velX, velY)
//     - per pixel: reprojection with the camera's rotation (and, with depth, translation):
//       a view-space point P was at M*P + t in the previous (shutter-scaled) camera.
//   Classic: frame accumulation; `keep` = share of the previous image kept per 1/60 s.
namespace MotionBlur
{
    struct CameraParams
    {
        float velX = 0.f, velY = 0.f;   // uniform mode velocity (UV)
        bool perPixel = false;          // reprojection instead of the uniform velocity
        bool useDepth = false;          // include camera translation (needs captured depth)
        bool dither = true;             // per-pixel sample jitter: smooth streaks without banding
        float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}; // current view -> previous view rotation (row-major)
        float t[3] = {0, 0, 0};                   // ... plus translation (blocks)
        float xScale = 1.f, yScale = 1.f;         // projection scales (cot(fov/2) / aspect, cot(fov/2))
        bool moving = false;            // anything to blur this frame
    };

    void ApplyCamera(ID3D11Device* device, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, const CameraParams& p);
    void ApplyClassic(ID3D11Device* device, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, float keep, float dt);

    // Depth for the cinematic style: copied from the game's depth buffer during the frame.
    void CaptureDepth(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT width, UINT height);
    void SetDepthProjection(float a, float b); // linear z = b / (depth - a); a <= 0 disables depth
    bool HasDepth();
    void NewFrame(); // forget last frame's depth

    void Reset();   // forget the trail history so it restarts from the current frame
    void Release(); // free GPU resources (unload)
}

// This frame's camera motion, computed by the Motion Blur module (modules/render/motionblur.cpp).
const MotionBlur::CameraParams& CurrentBlurParams();
