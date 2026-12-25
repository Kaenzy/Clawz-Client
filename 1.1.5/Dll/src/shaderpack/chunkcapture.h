#pragma once
#include <d3d11.h>
#include <vector>

// The game's world-pass draw calls (ID3D11DeviceContext::DrawIndexed on the immediate context, between the
// frame start and the UI stage), for passes that draw the world again: the shader pack's shadow map.
// The hook is installed once (Present thread) and costs a branch per draw when nothing listens.
namespace ChunkCapture
{
    void Install(ID3D11Device* device, ID3D11DeviceContext* context);
    void Release();
    void BeginFrame(); // after Present: the next world pass starts
    void EndWorld();   // UI stage start: the world is done

    // Terrain chunk draws of the current frame (stride-20 vertices: half4 position, unorm16x2 lightmap,
    // rgba8 colour, unorm16x2 atlas uv; RenderChunkConstants in VS slot 0). Recorded only while wanted; the
    // buffers are referenced until the next frame starts. Present/render thread only.
    struct Draw
    {
        ID3D11Buffer* vb = nullptr;
        UINT vbOffset = 0;
        ID3D11Buffer* ib = nullptr;
        DXGI_FORMAT ibFormat = DXGI_FORMAT_R16_UINT;
        UINT ibOffset = 0, count = 0, start = 0;
        INT base = 0;
        float origin[4] = {}; // CHUNK_ORIGIN_AND_SCALE: xyz relative to the camera, w = scale
        ID3D11ShaderResourceView* atlas = nullptr;
        bool translucent = false; // blended layer (water, glass, end portal)
        bool water = false;       // the water layer
        bool cutout = false;      // alpha-tested layers (plants, leaves); else texture alpha means nothing
        bool distant = false;     // the opaque layers of far chunks: their water and plants are in here too
        bool portal = false;      // the end portal (portal.material, its own shaders)
        int cull = 0;             // the game's rasterizer: 0 none, 1 back, 2 front; +4 = front faces counter-clockwise
    };
    // Entity model parts of the current frame (mobs, players, dropped items, block entities): the game's entity
    // materials (stride-16 vertices: half4 position, snorm8x4 normal, unorm16x2 uv; EntityConstants (112 bytes) in
    // VS slot 0, WorldConstants in slot 2), opaque and depth-writing ones only, up to the first person hand pass.
    // One draw per model part; WORLDVIEW places it (model -> game view space). Buffers referenced like Draw's.
    // kEntityHand: the first person hand and its item (own projection; gbuffers_hand, no shadow).
    enum EntityPass { kEntityBoth, kEntityCameraOnly, kEntityShadowOnly, kEntityHand };
    struct EntityDraw
    {
        ID3D11Buffer* vb = nullptr;
        UINT vbOffset = 0;
        UINT stride = 16; // 16 = models; 20 = extruded flat items (half4 position, snorm8x4 normal, rgba8 colour, unorm16x2 uv)
        ID3D11Buffer* ib = nullptr;
        DXGI_FORMAT ibFormat = DXGI_FORMAT_R16_UINT;
        UINT ibOffset = 0, count = 0, start = 0;
        INT base = 0;
        ID3D11ShaderResourceView* tex = nullptr; // the model texture (PS slot 0)
        // The game's material (its pixel shader decides alpha test, dye mask, texture layers): used to bake the
        // part's albedo. tex1/tex2 = layer textures (horse markings, armor), samplers 0..2.
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11InputLayout* layout = nullptr;
        ID3D11ShaderResourceView *tex1 = nullptr, *tex2 = nullptr;
        ID3D11SamplerState* samplers[3] = {};
        float worldView[16] = {};                // column-major, the game's WORLDVIEW for this part
        float light[4] = {};                     // TILE_LIGHT_COLOR (the game's brightness at the entity)
        float overlay[4] = {};                   // OVERLAY_COLOR (hurt / fire flash: rgb, a = strength)
        float change[4] = {};                    // CHANGE_COLOR (dyed parts: sheep wool, leather)
        float proj[16] = {};                     // PROJ (the first person hand has its own)
        // Enchantment glint: part of the same draw in Bedrock (GLINT materials: tex1 = the 128x128 glint texture,
        // two scrolling layers). glintUv = UV_OFFSET xy, UV_ROTATION xy, GLINT_UV_SCALE xy.
        bool glint = false;
        float glintColor[4] = {};
        float glintUv[6] = {};
        int cull = 0;                            // as Draw::cull
        int pass = kEntityBoth;                  // which passes draw it (SetEntityPass at record time)
    };
    const std::vector<EntityDraw>& EntityDraws();

    // Blended particle-material draws of the world pass (rain / snow, translucent particles: stride 16, VS cb0
    // 48 bytes; rain = GPU particles built by its vertex shader from per-frame constants, so it can't be fed to
    // gbuffers_weather). Full pipeline state with copies of the constant buffers made at draw time; the
    // WorldConstants copy has WORLDVIEWPROJ / PROJ flipped vertically (the pack's targets are GL-oriented).
    // Replayed by the pack after its translucents, like Iris's weather. Render thread, this frame only.
    struct ForwardDraw
    {
        ID3D11InputLayout* layout = nullptr;
        ID3D11Buffer* vb = nullptr;
        UINT stride = 0, vbOffset = 0;
        ID3D11Buffer* ib = nullptr;
        DXGI_FORMAT ibFormat = DXGI_FORMAT_R16_UINT;
        UINT ibOffset = 0;
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11Buffer *vsCb[4] = {}, *psCb[4] = {}; // our copies (not owned: a per-frame pool)
        ID3D11ShaderResourceView *vsSrv[4] = {}, *psSrv[4] = {};
        ID3D11SamplerState *vsSmp[4] = {}, *psSmp[4] = {};
        ID3D11BlendState* blend = nullptr;
        float blendFactor[4] = {};
        UINT sampleMask = 0xFFFFFFFF;
        ID3D11DepthStencilState* depth = nullptr;
        UINT stencilRef = 0;
        UINT count = 0, start = 0;
        INT base = 0;
    };
    const std::vector<ForwardDraw>& ForwardDraws();
    void SetWantForward(bool wanted); // record them from the next frame (asked every frame)
    void LogEntities(); // dev: clawz.page "entlist" logs the next frame's entity draws
    void HandPass(); // the world's depth was cleared again for the first person hand: no more entity draws this frame
    // Routes the entity draws that follow (render thread, during the world pass): kEntityShadowOnly draws are
    // recorded but never reach the screen (the game's draw is skipped); reset to kEntityBoth by the caller.
    void SetEntityPass(int pass);
    // The local player's full body for the shadow map in first person (the game draws none, First Person Body
    // a shifted one without the head). Wanted per frame like SetWanted; the callback (First Person Body) gets
    // the state at every frame start and at release (false).
    void SetWantPlayerShadow(bool wanted);
    extern void (*g_playerShadow)(bool wanted);

    void SetWanted(bool wanted); // set every frame by the consumer (the hook skips work otherwise)
    uint64_t Frame(); // counts BeginFrame: "asked for in the last frame" checks that a long frame can't break
    // The terrain layer the game draws from here on, -1 = none (its chunk loop is hooked in shaders.cpp). Exact, unlike
    // the pipeline state: near and far chunks of one layer have different materials. Never called = guessed from that.
    void SetLayer(int layer);
    const std::vector<Draw>& Draws();
    // Every chunk within `radius` blocks as it was last drawn, also off screen, origins relative to this frame's
    // camera: the shadow pass needs what casts shadows into view, not only what the camera drew. Called once a frame.
    // A chunk drawn again replaces its old mesh; one the game has dropped goes after a moment.
    const std::vector<Draw>& Nearby(float radius);
    // The world depth buffer as it was before the first translucent chunk draw of this frame (Iris depthtex1:
    // no water), copied while recording; null when the frame had no translucent chunks. May be multisampled.
    ID3D11ShaderResourceView* PreTranslucentDepth();
    // The world colour at the same moment (resolved to one sample, D3D orientation); null when not captured.
    ID3D11ShaderResourceView* PreTranslucentColor();
    // Depth of the world draws that aren't terrain chunks (entities, block entities, hand), single sample R32F,
    // redrawn into our own buffer; null until the first such draw. Read it only in frames that recorded.
    ID3D11ShaderResourceView* EntityDepth();
    bool OwnsDepthView(ID3D11DepthStencilView* dsv); // ours (the frame's depth clear counting skips it)

    // Dev: clawz.page "chunkprobe" logs the next frame's world draws grouped by shaders/vertex format,
    // with one chunk's vertex bytes and constants.
    void Probe();
    void ProbeSequence(ID3D11DeviceContext* ctx, const char* call, UINT count); // other draw calls (profiler hooks, dev)

    // The profiler's DrawIndexed count (dev builds), called for every draw on any context.
    extern void (*g_countDrawIndexed)(ID3D11DeviceContext* ctx, UINT indexCount);
}
