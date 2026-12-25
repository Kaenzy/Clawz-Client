#pragma once
#include <d3d11.h>
#include "imgui.h"
#include <cstdint>
#include <string>
#include <vector>

// Skybox renderer: one fullscreen pass that turns each pixel into a view direction and shades it,
// either from an equirectangular image (built-in, a custom file, or a cubemap converted to one) or a
// procedural style. Images load on a background thread; Draw returns false until they are ready.
namespace Sky
{
    void Init(ID3D11Device* device, ID3D11DeviceContext* context);
    void Release(); // also waits for a running image load

    enum Style { kImage, kGradient, kSpace, kAurora, kRainbow, kBlocky };
    enum NightMode { kNightDarken, kNightImage, kNightSpace, kNightKeep };

    struct Params
    {
        int style = kImage;
        float rotation = 0.f; // radians around the vertical axis
        float time = 0.f;     // seconds (animation)
        float brightness = 1.f, saturation = 1.f;
        float night = 0.f;    // 0 day .. 1 night
        int nightMode = kNightDarken;
        float stars = 0.6f;   // star density 0..1 (space / aurora / night)
        ImVec4 colors[6];     // gradient top, horizon; nebula, nebula 2 (space / aurora); aurora a, b
        float clouds = 0.5f, cloudSpeed = 1.f; // blocky: cloud cover 0..1, drift speed
    };

    // Image sources: "builtin:SKY_CLOUDS" (embedded resource) or a path (UTF-8) to an image file or
    // a folder of six faces. `night` is only used with kNightImage ("" = none).
    void SetImages(const std::string& day, const std::string& night);
    void Reload(); // read the current images again (files changed)
    bool Loading();
    // Marketplace: an image shown by Preview() instead of the day image ("" = none).
    void SetPreviewImage(const std::string& key);
    bool PreviewImageReady();
    // Worker-thread helpers (COM initialised): decode any image file to RGBA (halved until <= maxW
    // wide), write RGBA as a fresh JPEG.
    bool DecodeImage(const std::wstring& path, std::vector<uint8_t>& rgba, int& w, int& h, int maxW);
    bool DecodeImageBytes(const std::string& bytes, std::vector<uint8_t>& rgba, int& w, int& h, int maxW);
    bool SaveJpeg(const std::wstring& path, const std::vector<uint8_t>& rgba, int w, int h);
    const char* LoadError(); // last failed image (empty if none)

    // Sky color at the horizon when looking along `yaw` (radians, same convention as the shader:
    // 0 = -Z), for matching the fog to it.
    ImVec4 HorizonColor(const Params& p, float yaw);

    // Into the currently bound render target, camera from glm view / projection matrices.
    bool Draw(const Params& p, const float* view, const float* proj);
    // Offscreen preview (w x h) looking along yaw/pitch (degrees); 0 when nothing can be drawn yet.
    // target 0 = the preview dock, 1 = the marketplace window.
    ImTextureID Preview(const Params& p, int w, int h, float yaw, float pitch, int target = 0);

    void Benchmark(); // debug (clawz.page "skybench"): logs the GPU time of each style, full screen
    std::wstring Folder();                 // ...\LocalState\skyboxes\ (created)
    std::vector<std::string> ListCustom(); // entries in Folder(): image files and six-face folders
}
