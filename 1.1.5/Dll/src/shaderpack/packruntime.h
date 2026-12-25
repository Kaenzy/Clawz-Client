// Runs a Java shader pack's full-screen passes (deferred*, composite*, final) on the finished world image.
// Stage 1 of the Shaders module: the game still renders the world itself; its image becomes colortex0, its
// depth depthtex0..2, normals are rebuilt from depth. All pack targets keep OpenGL orientation (row 0 = bottom);
// game images are flipped on the way in and the final image on the way out.
#pragma once
#include <d3d11.h>
#include <array>
#include <map>
#include <utility>
#include <vector>
#include <string>

namespace PackRuntime
{
    // Per-frame game state the pack's uniforms are built from.
    struct Frame
    {
        float view[16];        // world camera view (column-major, camera-relative, may hold a third-person offset)
        float proj[16];        // world camera projection (D3D 0..1 depth, right-handed glm)
        double viewPos[3];     // camera position in world coordinates
        int worldTime = 6000;  // ticks since day 0 (Java convention: 0 = sunrise, 6000 = noon)
        float worldTimePartial = 0.f; // partial tick (0..1): Java's celestial angle includes it, so the sun moves every frame
        float rain = 0.f, thunder = 0.f;
        int eyeIn = 0;         // isEyeInWater: 0 air, 1 water, 2 lava
        int dimension = 0;     // 0 overworld, 1 nether, 2 end (Bedrock ids)
        float fogColor[3] = {0.7f, 0.8f, 1.f};
        float skyColor[3] = {0.7f, 0.8f, 1.f}; // Java's skyColor: the sky's, also while the eye is in a fluid
        float frameTime = 1.f / 60.f;
        float eyeLight[2] = {0.f, 15.f}; // block, sky light level (0..15) at the camera; Iris eyeBrightness = x16
        // Held item (main hand; 1.1.5 has no off hand): Java-style item name ("torch", "jack_o_lantern", "" = empty),
        // the block's legacy name for block items (block.properties names), and the block's light emission (0..15).
        char heldItem[48] = {};
        char heldBlock[48] = {};
        float heldLight = 0.f;
        float renderDistance = 0.f; // blocks (PerFrameConstants RENDER_DISTANCE); 0 = unknown
        // Biome under the player as Iris names it ("PLAINS" -> BIOME_PLAINS, category "PLAINS" -> CAT_PLAINS);
        // empty = guessed from the dimension. precipitation: 0 none, 1 rain, 2 snow.
        std::string biome, category;
        int precipitation = -1;
        float temperature = 0.8f, rainfall = 0.4f;
    };

    enum class Status { Off, Compiling, Ready, Failed };

    // Starts loading `pack` (folder or .zip) on a worker thread: the pack's `profile` (empty = its defaults),
    // then option overrides (name -> value) on top. Same arguments as the current load = nothing to do.
    void Load(const std::wstring& pack, const std::wstring& cacheDir, const std::string& profile,
              const std::map<std::string, std::string>& overrides);
    void Deactivate(); // turn off / retry without waiting for in-flight FXC calls
    void Unload();     // shutdown only: joins the compiler before glslang or the DLL goes away
    Status GetStatus(std::string* text = nullptr);
    bool Drawing(); // the pack's image replaces the game's (also while its changed options compile)
    // Shadow distance (blocks) while the pack draws its shadow pass, else 0: the game also draws chunks this close out
    // of view (hkFlood in shaders.cpp), so their shadows can fall into it.
    float ShadowReach();

    // Render thread, UI stage start. depthSrv = copy of the world depth, handSrv = the first-person hand's
    // depth (separate pass) or null; both the same size/format/samples (depthDesc). Writes the result into the
    // back buffer. False = nothing drawn (not ready / not in a world).
    bool Apply(ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, ID3D11ShaderResourceView* depthSrv,
               ID3D11ShaderResourceView* handSrv, const D3D11_TEXTURE2D_DESC& depthDesc, const Frame& frame,
               ID3D11ShaderResourceView* colorMsSrv = nullptr); // the world's multisampled colour (same samples as depth)
    void Release(); // GPU objects (unload, device loss)
    // Render thread only. The settings page starts the sample after the menu closes.
    const std::string& PerfSummary();
    double LastGpuMs();
    bool Measuring();

    // Debug: run only the first `passes` passes (-1 = all) and show colortex `view` (-1 = final, -2 = depth).
    void Debug(int passes, int view);
#ifdef CLAWZ_DEV
    void DebugReplay(int flags);
#endif
    void DebugNoMerge(bool off); // dev: old depth-compare restore, game depth kept (A/B)
    void DebugNoBlockIds(bool off); // dev: mc_Entity without block.properties ids (A/B)
    void DebugCull(int mode);       // dev: chunk face culling 0 none, 1 the game's (default), 2 inverted
    void DebugNoEntities(bool off); // dev: true = the game's own entities instead of gbuffers_entities
    void DebugDumpAtlas(const char* block); // dev: logs atlas texels of a block's faces
    void DebugQuadStats(const char* blocks); // dev: averages the game's vertex colour / lightmap per face of blocks
    void DebugNoShadow(bool off);  // dev: skip the shadow pass (A/B)
    void DebugNoTerrain(bool off); // dev: skip the pack's terrain (A/B)
    void DebugOpaqueSolid(bool on);
    void DebugNoWater(bool off);
    void DebugRawParticles(bool raw);
    void DebugImages(int bits);
    void DebugPerf(int frames); // logs GPU ms per stage of the pack's frame (packperf: lines) // dev: particles straight into the scene (A/B for the particle layer)
    void DebugNanScan(); // dev: logs non-finite texels per pack target after every stage of the next frame
    void DebugDumpWaterMask();
    void DebugProbeLog(const std::vector<std::pair<int, int>>& points); // GL pixel coords, logs the shown view once
    std::string Describe(); // pass list with draw buffers and samplers, for the log
    void DebugProbe(const std::vector<std::pair<int, int>>& points); // GL pixel coords read back each frame
    std::vector<std::array<float, 4>> DebugProbeValues();
}
