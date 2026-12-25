#pragma once
#include <d3d11.h>
#include "packruntime.h"

// Post-processing on the finished world image, before the game's HUD (dllmain: UI stage start).
// One final pass does sharpen -> depth fog -> bloom -> color grading -> vignette -> grain; bloom adds a
// bright pass and blurs at quarter resolution. Fog needs the world depth: captured at the world's
// mid-frame depth clear (first person: before the hand) and again at the UI stage (then holding only
// the hand, which stays unfogged; without a hand pass it is the world).
namespace Post
{
    struct Fog
    {
        float distance = 48.f; // blocks where the fog is (almost) solid
        float softness = 0.6f; // 0 = sharp wall .. 1 = gradual from the camera
        float opacity = 1.f;
        float sky = 1.f;       // how much the sky gets fogged (0 = not at all)
        float color[3] = {0.7f, 0.77f, 0.87f};
        float pitch = 0.f;     // camera pitch in degrees (positive = down), for the sky
    };
    struct Grade
    {
        float exposure = 1.f, contrast = 1.f, saturation = 1.f;
        float temperature = 0.f, tint = 0.f, lift = 0.f; // -1..1, -1..1, 0..0.1
        float shadows[3] = {}, highlights[3] = {};       // split toning offsets
        float bloom = 0.f, bloomThreshold = 0.7f;
        float vignette = 0.f, grain = 0.f, sharpen = 0.f;
    };
    // Dynamic light: a point light at the camera (the held torch), lighting the world by depth.
    struct Light
    {
        float color[3] = {1.f, 0.72f, 0.42f};
        float strength = 1.f; // 0..2 (fades in/out when switching items)
        float radius = 14.f;  // blocks until the light is gone
        float flicker = 0.f;  // 0..1
    };

    // Render thread, every frame the effect should run (a wish lasts a quarter second).
    void SetFog(const Fog& f);
    void SetGrade(const Grade& g);
    void SetLight(const Light& l);
    bool WantsDepth();

    // Shader pack (PackRuntime): a wish carrying the game state; the camera fields are filled at the UI stage.
    void SetPack(const PackRuntime::Frame& f);
    bool PackOn();
    ID3D11ShaderResourceView* PackHandDepth(bool* ms); // after ApplyPack: depth holding the first-person hand alone, or null
    // UI stage start, before Apply. True = the pack drew this frame.
    bool ApplyPack(ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, ID3D11DepthStencilView* worldDsv, bool handPass);

    void SetProjection(float a, float b, float xScale, float yScale); // linear z = b / (d - a)
    void NewFrame();
    void CaptureWorldDepth(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv); // mid-frame clear
    void CaptureWorldColor(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Resource* msaaColor); // at its resolve
    void Apply(ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, ID3D11DepthStencilView* worldDsv, float time);
    void Release();
}
