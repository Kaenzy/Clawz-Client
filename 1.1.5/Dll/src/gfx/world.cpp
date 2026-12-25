#include "world.h"
#include "game.h"
#include "menu.h"
#include "modules.h"
#include "MinHook.h"
#include <windows.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace
{
    // ---- Camera capture -------------------------------------------------------------------
    // Matrix upload (@0x140720C30): copies the stack tops into WorldConstants (WORLDVIEWPROJ = P*V*W,
    // WORLD, WORLDVIEW, PROJ) before draws. The view and projection tops it reads are the camera used
    // for whatever is drawn next; the last ones before the hand pass belong to the world.
    uint8_t* s_stacks = nullptr; // view stack; world = +0x20, projection = +0x40 (each: +8 end pointer)
    using UploadFn = void(__fastcall*)(void* self, void* ctx);
    UploadFn oUpload;
    float s_view[16], s_proj[16];
    std::atomic<bool> s_haveCamera = false;
    // Camera from the game's camera setup this frame (preferred: the last matrix upload before our
    // pass can belong to anything, e.g. a pass with its own projection).
    float s_setupView[16], s_setupProj[16];
    bool s_haveSetup = false;

    const float* Top(int stack) { return reinterpret_cast<const float*>(*reinterpret_cast<uint8_t**>(s_stacks + stack * 0x20 + 8) - 0x40); }

    void __fastcall hkUpload(void* self, void* ctx)
    {
        memcpy(s_view, Top(0), sizeof s_view);
        memcpy(s_proj, Top(2), sizeof s_proj);
        s_haveCamera = true;
        oUpload(self, ctx);
    }

    // Column-major 4x4 (glm layout): m[col * 4 + row].
    void Mul4(const float* a, const float* b, float* out)
    {
        float r[16];
        for (int c = 0; c < 4; ++c)
            for (int row = 0; row < 4; ++row)
                r[c * 4 + row] = a[0 * 4 + row] * b[c * 4 + 0] + a[1 * 4 + row] * b[c * 4 + 1] + a[2 * 4 + row] * b[c * 4 + 2] +
                                 a[3 * 4 + row] * b[c * 4 + 3];
        memcpy(out, r, sizeof r);
    }

    // Camera of the frame being drawn (set in Render) and of the last finished frame (for Project).
    struct Camera
    {
        float viewProj[16];
        World::Vec3 origin; // world position the game renders relative to
        World::Vec3 eye;    // where the camera really is (third person: behind / in front of the player)
        bool valid = false;
    };
    Camera s_frame, s_shown;
    float s_partial = 0.f;
    bool s_rendered = false;

    // ---- Geometry ---------------------------------------------------------------------------
    struct Vertex
    {
        float x, y, z; // relative to the camera origin
        uint32_t color;
    };
    std::vector<Vertex> s_depthTris, s_xrayTris;

    ID3D11VertexShader* s_vs;
    ID3D11PixelShader* s_ps;
    ID3D11InputLayout* s_layout;
    ID3D11Buffer *s_vb, *s_cb;
    UINT s_vbCapacity = 0;
    ID3D11BlendState* s_blend;
    ID3D11RasterizerState* s_raster;
    ID3D11DepthStencilState *s_depthLess, *s_depthGreater, *s_depthOff;
    bool s_failed = false;

    // Deferred overlay (while a shader pack replaces the world image): the shapes go into a transparent target of
    // their own, still depth-tested against the world, and are composited over the pack's final image.
    bool s_deferred = false, s_overlayReady = false;
    ID3D11Texture2D *s_ovTex = nullptr, *s_ovResolved = nullptr;
    ID3D11RenderTargetView* s_ovRtv = nullptr;
    ID3D11ShaderResourceView* s_ovSrv = nullptr;
    D3D11_TEXTURE2D_DESC s_ovDesc{};
    ID3D11VertexShader* s_ovVs = nullptr;
    ID3D11PixelShader* s_ovPs[3] = {}; // no hand mask, hand depth, hand depth (multisampled)
    ID3D11BlendState* s_ovBlend = nullptr;

    template <class T>
    void SafeRelease(T*& p)
    {
        if (p) p->Release();
        p = nullptr;
    }

    const char* kShader = R"(
        cbuffer Camera : register(b0) { float4x4 viewProj; };
        struct VI { float3 pos : POSITION; float4 col : COLOR; };
        struct VO { float4 pos : SV_Position; float4 col : COLOR; };
        VO vs(VI i) { VO o; o.pos = mul(viewProj, float4(i.pos, 1)); o.col = i.col; return o; }
        float4 ps(VO i) : SV_Target { return i.col; }
    )";

    bool CreatePipeline(ID3D11Device* dev)
    {
        ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
        // Column-major constant layout matches glm's memory order, so mul(M, v) is the game's M * v.
        const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_PACK_MATRIX_COLUMN_MAJOR;
        if (FAILED(D3DCompile(kShader, strlen(kShader), "world", nullptr, nullptr, "vs", "vs_4_0", flags, 0, &vsb, &err)) ||
            FAILED(D3DCompile(kShader, strlen(kShader), "world", nullptr, nullptr, "ps", "ps_4_0", flags, 0, &psb, &err)))
        {
            Log("world: shader compile failed: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            SafeRelease(err); SafeRelease(vsb); SafeRelease(psb);
            return false;
        }
        dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &s_vs);
        dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &s_ps);
        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        dev->CreateInputLayout(layout, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &s_layout);
        SafeRelease(vsb); SafeRelease(psb);

        D3D11_BUFFER_DESC cb = {};
        cb.ByteWidth = 64;
        cb.Usage = D3D11_USAGE_DYNAMIC;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        dev->CreateBuffer(&cb, nullptr, &s_cb);

        D3D11_BLEND_DESC bd = {};
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bd, &s_blend);

        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        rd.MultisampleEnable = TRUE;
        rd.AntialiasedLineEnable = TRUE;
        dev->CreateRasterizerState(&rd, &s_raster);

        D3D11_DEPTH_STENCIL_DESC dd = {};
        dd.DepthEnable = TRUE;
        dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; // test against the world, never write
        dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        dev->CreateDepthStencilState(&dd, &s_depthLess);
        dd.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
        dev->CreateDepthStencilState(&dd, &s_depthGreater);
        dd.DepthEnable = FALSE;
        dev->CreateDepthStencilState(&dd, &s_depthOff);
        return s_vs && s_ps && s_layout && s_cb && s_blend && s_raster && s_depthLess && s_depthGreater && s_depthOff;
    }

    bool EnsureVertexBuffer(ID3D11Device* dev, UINT count)
    {
        if (count <= s_vbCapacity && s_vb) return true;
        SafeRelease(s_vb);
        s_vbCapacity = std::max<UINT>(count + count / 2, 4096);
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = s_vbCapacity * sizeof(Vertex);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateBuffer(&bd, nullptr, &s_vb))) { s_vbCapacity = 0; return false; }
        return true;
    }

    // Everything the pass touches, restored afterwards.
    struct StateBackup
    {
        ID3D11RasterizerState* raster = nullptr;
        ID3D11BlendState* blend = nullptr;
        FLOAT blendFactor[4];
        UINT sampleMask = 0;
        ID3D11DepthStencilState* depth = nullptr;
        UINT stencilRef = 0;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11GeometryShader* gs = nullptr;
        ID3D11Buffer* cb = nullptr;
        ID3D11InputLayout* layout = nullptr;
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        ID3D11Buffer* vb = nullptr;
        UINT stride = 0, offset = 0;

        void Save(ID3D11DeviceContext* c)
        {
            c->RSGetState(&raster);
            c->OMGetBlendState(&blend, blendFactor, &sampleMask);
            c->OMGetDepthStencilState(&depth, &stencilRef);
            c->VSGetShader(&vs, nullptr, nullptr);
            c->PSGetShader(&ps, nullptr, nullptr);
            c->GSGetShader(&gs, nullptr, nullptr);
            c->VSGetConstantBuffers(0, 1, &cb);
            c->IAGetInputLayout(&layout);
            c->IAGetPrimitiveTopology(&topology);
            c->IAGetVertexBuffers(0, 1, &vb, &stride, &offset);
        }
        void Restore(ID3D11DeviceContext* c)
        {
            c->RSSetState(raster);
            c->OMSetBlendState(blend, blendFactor, sampleMask);
            c->OMSetDepthStencilState(depth, stencilRef);
            c->VSSetShader(vs, nullptr, 0);
            c->PSSetShader(ps, nullptr, 0);
            c->GSSetShader(gs, nullptr, 0);
            c->VSSetConstantBuffers(0, 1, &cb);
            c->IASetInputLayout(layout);
            c->IASetPrimitiveTopology(topology);
            c->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            SafeRelease(raster); SafeRelease(blend); SafeRelease(depth); SafeRelease(vs); SafeRelease(ps);
            SafeRelease(gs); SafeRelease(cb); SafeRelease(layout); SafeRelease(vb);
        }
    };

    // Entity: pos +0x88 (eye level), previous tick's pos +0x94.
    bool ReadPos(uintptr_t e, World::Vec3& cur, World::Vec3& prev)
    {
        return Game::Read(e + 0x88, cur) && Game::Read(e + 0x94, prev);
    }

    // Where the game's world-space origin is for the frame: the local player's interpolated eye.
    bool FrameOrigin(World::Vec3& out)
    {
        const uintptr_t p = Game::LocalPlayer();
        return p && World::EntityPos(p, out);
    }

    void Emit(std::vector<Vertex>& v, const World::Vec3& p, ImU32 c)
    {
        const World::Vec3 r = p - s_frame.origin;
        v.push_back({r.x, r.y, r.z, c});
    }
    // A depth view can be bound with the back buffer only if size and sample count match.
    bool Compatible(ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv)
    {
        if (!rtv || !dsv) return false;
        auto desc = [](ID3D11View* v, D3D11_TEXTURE2D_DESC& d) {
            ID3D11Resource* r = nullptr;
            v->GetResource(&r);
            ID3D11Texture2D* t = nullptr;
            const bool ok = r && SUCCEEDED(r->QueryInterface(IID_PPV_ARGS(&t)));
            if (ok) t->GetDesc(&d), t->Release();
            if (r) r->Release();
            return ok;
        };
        D3D11_TEXTURE2D_DESC a{}, b{};
        return desc(rtv, a) && desc(dsv, b) && a.Width == b.Width && a.Height == b.Height && a.SampleDesc.Count == b.SampleDesc.Count;
    }
}

namespace World
{
    void Install()
    {
        uint8_t* upload = Modules::FindPattern(
            "48 89 5C 24 18 48 89 7C 24 20 55 48 8D 6C 24 F0 48 81 EC 10 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 00 80 3D");
        // The upload reads the view stack's end pointer first: mov rax/rcx, [rip + view+8] ... use the
        // swing pattern's world stack instead (see render.cpp): view = world - 0x20, projection = world + 0x20.
        if (uint8_t* lea = Modules::FindPattern("44 0F 28 D2 88 54 24 44 48 8B F1 48 8D 54 24 48 48 8D 0D"))
            s_stacks = lea + 23 + *reinterpret_cast<int32_t*>(lea + 19) - 0x20;
        if (!upload || !s_stacks || MH_CreateHook(upload, &hkUpload, reinterpret_cast<void**>(&oUpload)) != MH_OK ||
            MH_EnableHook(upload) != MH_OK)
        {
            Log("world: camera capture unavailable (upload %p, stacks %p)", upload, s_stacks);
            s_stacks = nullptr;
            return;
        }
        Log("world: hooked matrix upload at %p, stacks %p", upload, s_stacks);
    }

    bool Ready() { return s_shown.valid; }
    Vec3 CameraPos() { return s_shown.origin; }
    Vec3 ViewPos() { return s_shown.eye; }
    float PartialTick() { return s_partial; }
    void SetPartialTick(float a) { s_partial = std::clamp(a, 0.f, 1.f); }

    bool EntityPos(uintptr_t entity, Vec3& out)
    {
        Vec3 cur, prev;
        if (!ReadPos(entity, cur, prev)) return false;
        // A teleport (or spawn) leaves prev far away for one tick: don't sweep across the world.
        const Vec3 d = cur - prev;
        if (d.x * d.x + d.y * d.y + d.z * d.z > 64.f) prev = cur;
        out = prev + (cur - prev) * s_partial;
        return true;
    }

    int Players(uintptr_t* out, int max) { return Game::Players(out, max); }
    bool Sneaking(uintptr_t entity) { return Game::Sneaking(entity); }
    bool OnGround(uintptr_t entity) { return Game::OnGround(entity); }
    bool ActorTickPos(uintptr_t entity, Vec3& now, Vec3& prev) { return ReadPos(entity, now, prev); }
    bool ActorRotation(uintptr_t entity, float& pitch, float& yaw) { return Game::Read(entity + 0xB8, pitch) && Game::Read(entity + 0xBC, yaw); }

    bool Project(const Vec3& p, ImVec2& out)
    {
        if (!s_shown.valid) return false;
        const Vec3 r = p - s_shown.origin;
        const float* m = s_shown.viewProj;
        const float x = m[0] * r.x + m[4] * r.y + m[8] * r.z + m[12];
        const float y = m[1] * r.x + m[5] * r.y + m[9] * r.z + m[13];
        const float w = m[3] * r.x + m[7] * r.y + m[11] * r.z + m[15];
        if (w <= 0.05f) return false;
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        out = {(x / w * 0.5f + 0.5f) * size.x, (0.5f - y / w * 0.5f) * size.y};
        return true;
    }

    float Distance(const Vec3& p)
    {
        const Vec3 d = p - s_shown.origin;
        return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    }

    void Triangle(const Vec3& a, const Vec3& b, const Vec3& c, ImU32 ca, ImU32 cb, ImU32 cc, bool xray)
    {
        auto& v = xray ? s_xrayTris : s_depthTris;
        Emit(v, a, ca);
        Emit(v, b, cb);
        Emit(v, c, cc);
    }

    void Quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, ImU32 ca, ImU32 cb, ImU32 cc, ImU32 cd, bool xray)
    {
        Triangle(a, b, c, ca, cb, cc, xray);
        Triangle(a, c, d, ca, cc, cd, xray);
    }

    ImU32 Rainbow(float t, float alpha, float saturation)
    {
        float r, g, b;
        ImGui::ColorConvertHSVtoRGB(t - std::floor(t), saturation, 1.f, r, g, b);
        return IM_COL32(int(r * 255), int(g * 255), int(b * 255), int(std::clamp(alpha, 0.f, 1.f) * 255));
    }

    bool DepthMatches(ID3D11RenderTargetView* target, ID3D11DepthStencilView* depth) { return Compatible(target, depth); }

    void NewFrame() { s_rendered = false, s_haveSetup = false, s_overlayReady = false; }
    void SetDeferred(bool on) { s_deferred = on; }

    // The deferred shapes over the finished image (premultiplied by the blend they were drawn with). Where the
    // first-person hand is (hand depth < 1; that depth buffer holds the hand alone), the hand stays in front.
    void CompositeOverlay(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* back, ID3D11ShaderResourceView* handDepth, bool handMs)
    {
        if (!s_overlayReady || !s_ovSrv || !back) return;
        s_overlayReady = false;
        if (!s_ovVs)
        {
            static const char* kSrc = R"(
                Texture2D<float4> shapes : register(t0);
                #ifdef HANDMS
                Texture2DMS<float> hand : register(t1);
                #define HAND(p) hand.Load(p, 0)
                #else
                Texture2D<float> hand : register(t1);
                #define HAND(p) hand.Load(int3(p, 0))
                #endif
                float4 vs(uint id : SV_VertexID) : SV_Position { return float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 0, 1); }
                float4 ps(float4 pos : SV_Position) : SV_Target
                {
                #ifdef HAND_ON
                    if (HAND(int2(pos.xy)) < 1.0) discard;
                #endif
                    return shapes.Load(int3(int2(pos.xy), 0));
                }
            )";
            auto compile = [&](const char* entry, const char* target, const D3D_SHADER_MACRO* defs) -> ID3DBlob* {
                ID3DBlob *b = nullptr, *err = nullptr;
                if (FAILED(D3DCompile(kSrc, strlen(kSrc), "worldoverlay", defs, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err)))
                    Log("world: overlay shader failed: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
                SafeRelease(err);
                return b;
            };
            const D3D_SHADER_MACRO none[] = {{nullptr, nullptr}}, hand[] = {{"HAND_ON", "1"}, {nullptr, nullptr}},
                                   handMsDefs[] = {{"HAND_ON", "1"}, {"HANDMS", "1"}, {nullptr, nullptr}};
            if (ID3DBlob* b = compile("vs", "vs_5_0", none)) dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_ovVs), b->Release();
            const D3D_SHADER_MACRO* sets[3] = {none, hand, handMsDefs};
            for (int i = 0; i < 3; ++i)
                if (ID3DBlob* b = compile("ps", "ps_5_0", sets[i])) dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_ovPs[i]), b->Release();
            D3D11_BLEND_DESC bd = {};
            bd.RenderTarget[0].BlendEnable = TRUE;
            bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE, bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA, bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
            bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO, bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE, bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
            bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            dev->CreateBlendState(&bd, &s_ovBlend);
        }
        ID3D11PixelShader* ps = s_ovPs[handDepth ? (handMs ? 2 : 1) : 0];
        if (!s_ovVs || !ps || !s_ovBlend || !s_raster) return;
        StateBackup saved;
        saved.Save(ctx);
        ID3D11RenderTargetView* prevRtv = nullptr;
        ID3D11DepthStencilView* prevDsv = nullptr;
        ctx->OMGetRenderTargets(1, &prevRtv, &prevDsv);
        ctx->OMSetRenderTargets(1, &back, nullptr);
        D3D11_VIEWPORT vp{0, 0, (float)s_ovDesc.Width, (float)s_ovDesc.Height, 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(s_ovVs, nullptr, 0);
        ctx->HSSetShader(nullptr, nullptr, 0), ctx->DSSetShader(nullptr, nullptr, 0), ctx->GSSetShader(nullptr, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ID3D11ShaderResourceView* in[2] = {s_ovSrv, handDepth};
        ctx->PSSetShaderResources(0, 2, in);
        ctx->RSSetState(s_raster);
        const float factor[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(s_ovBlend, factor, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(s_depthOff, 0);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none2[2] = {};
        ctx->PSSetShaderResources(0, 2, none2);
        saved.Restore(ctx);
        ctx->OMSetRenderTargets(1, &prevRtv, prevDsv);
        SafeRelease(prevRtv), SafeRelease(prevDsv);
    }

    bool StackCamera(float* view, float* proj)
    {
        return s_stacks && Game::Read(Top(0), view, 64) && Game::Read(Top(2), proj, 64);
    }

    bool WorldProjection(float* proj)
    {
        if (!s_haveSetup) return false;
        memcpy(proj, s_setupProj, sizeof s_setupProj);
        return true;
    }

    bool WorldCamera(float* view, float* proj)
    {
        if (!s_haveSetup) return false;
        memcpy(view, s_setupView, sizeof s_setupView);
        memcpy(proj, s_setupProj, sizeof s_setupProj);
        return true;
    }

    void CameraSetup(const void* stack)
    {
        if (s_haveSetup || !stack) return; // first setup of the frame = the world camera
        const uintptr_t s = reinterpret_cast<uintptr_t>(stack);
        uintptr_t viewEnd = 0, projEnd = 0;
        if (!Game::Read(s + 8, viewEnd) || !Game::Read(s + 0x48, projEnd) ||
            !Game::Read(reinterpret_cast<const void*>(viewEnd - 0x40), s_setupView, 64) ||
            !Game::Read(reinterpret_cast<const void*>(projEnd - 0x40), s_setupProj, 64))
            return;
        s_haveSetup = true;
    }

    void Render(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, ID3D11DepthStencilView* depth)
    {
        if (s_rendered || !s_stacks || !s_haveCamera || !target) return;
        s_rendered = true;
        Vec3 origin;
        if (!FrameOrigin(origin))
        {
            s_shown.valid = false;
            return;
        }
        if (s_haveSetup)
        {
            static bool logged = false;
            float diff = 0.f;
            for (int i = 0; i < 16; ++i) diff = std::max(diff, std::fabs(s_setupView[i] - s_view[i]) + std::fabs(s_setupProj[i] - s_proj[i]));
            if (diff > 0.01f && !logged) logged = true, Log("world: last upload's camera differs from the camera setup (%.3f); using the setup", diff);
            Mul4(s_setupProj, s_setupView, s_frame.viewProj);
        }
        else Mul4(s_proj, s_view, s_frame.viewProj);
        // Camera position = origin - R^T t of the (origin-relative) view matrix.
        const float* v = s_haveSetup ? s_setupView : s_view;
        s_frame.eye = origin - Vec3{v[0] * v[12] + v[1] * v[13] + v[2] * v[14], v[4] * v[12] + v[5] * v[13] + v[6] * v[14],
                                    v[8] * v[12] + v[9] * v[13] + v[10] * v[14]};
        s_frame.origin = origin;
        s_frame.valid = true;

        s_depthTris.clear();
        s_xrayTris.clear();
        Modules::DrawWorld();
        s_shown = s_frame;

        if (s_depthTris.empty() && s_xrayTris.empty()) return;
        if (s_failed) return;
        if (!s_vs && !CreatePipeline(dev))
        {
            s_failed = true;
            return;
        }

        // Draw into the back buffer; depth-test against the world's depth when it matches it.
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        ctx->OMGetRenderTargets(1, &rtv, &dsv); // restored afterwards
        ID3D11DepthStencilView* test = Compatible(target, depth) ? depth : nullptr;
        static int s_depthLogged = -1;
        if (s_depthLogged != (test != nullptr))
        {
            s_depthLogged = test != nullptr;
            Log("world: drawing %s", test ? "with the world's depth (occluded by blocks)" : "without depth (depth view missing or incompatible)");
        }
        const UINT total = static_cast<UINT>(s_depthTris.size() + s_xrayTris.size());
        if (EnsureVertexBuffer(dev, total))
        {
            StateBackup saved;
            saved.Save(ctx);
            D3D11_MAPPED_SUBRESOURCE map;
            if (SUCCEEDED(ctx->Map(s_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
            {
                memcpy(map.pData, s_depthTris.data(), s_depthTris.size() * sizeof(Vertex));
                memcpy(static_cast<Vertex*>(map.pData) + s_depthTris.size(), s_xrayTris.data(), s_xrayTris.size() * sizeof(Vertex));
                ctx->Unmap(s_vb, 0);
            }
            if (SUCCEEDED(ctx->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
            {
                memcpy(map.pData, s_frame.viewProj, 64);
                ctx->Unmap(s_cb, 0);
            }
            if (s_deferred)
            {
                // Same size and sample count as the game's target, so the world's depth view still binds with it.
                D3D11_TEXTURE2D_DESC td{};
                ID3D11Resource* r = nullptr;
                target->GetResource(&r);
                ID3D11Texture2D* t2 = nullptr;
                if (r && SUCCEEDED(r->QueryInterface(IID_PPV_ARGS(&t2)))) t2->GetDesc(&td), t2->Release();
                if (r) r->Release();
                if (td.Width && (!s_ovTex || td.Width != s_ovDesc.Width || td.Height != s_ovDesc.Height || td.SampleDesc.Count != s_ovDesc.SampleDesc.Count))
                {
                    SafeRelease(s_ovSrv), SafeRelease(s_ovRtv), SafeRelease(s_ovTex), SafeRelease(s_ovResolved);
                    D3D11_TEXTURE2D_DESC d{td.Width, td.Height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, td.SampleDesc, D3D11_USAGE_DEFAULT,
                                           D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
                    s_ovDesc = d;
                    bool ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &s_ovTex)) && SUCCEEDED(dev->CreateRenderTargetView(s_ovTex, nullptr, &s_ovRtv));
                    if (ok && d.SampleDesc.Count > 1)
                    {
                        d.SampleDesc = {1, 0}, d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                        ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &s_ovResolved)) && SUCCEEDED(dev->CreateShaderResourceView(s_ovResolved, nullptr, &s_ovSrv));
                    }
                    else if (ok) ok = SUCCEEDED(dev->CreateShaderResourceView(s_ovTex, nullptr, &s_ovSrv));
                    if (!ok) SafeRelease(s_ovSrv), SafeRelease(s_ovRtv), SafeRelease(s_ovTex), SafeRelease(s_ovResolved);
                }
                if (s_ovRtv)
                {
                    const float clear[4] = {0, 0, 0, 0};
                    ctx->ClearRenderTargetView(s_ovRtv, clear);
                    target = s_ovRtv;
                    s_overlayReady = true;
                }
            }
            ctx->OMSetRenderTargets(1, &target, test);
            ctx->HSSetShader(nullptr, nullptr, 0);
            ctx->DSSetShader(nullptr, nullptr, 0);
            const UINT stride = sizeof(Vertex), offset = 0;
            ctx->IASetVertexBuffers(0, 1, &s_vb, &stride, &offset);
            ctx->IASetInputLayout(s_layout);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(s_vs, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &s_cb);
            ctx->GSSetShader(nullptr, nullptr, 0);
            ctx->PSSetShader(s_ps, nullptr, 0);
            ctx->RSSetState(s_raster);
            const float factor[4] = {0, 0, 0, 0};
            ctx->OMSetBlendState(s_blend, factor, 0xFFFFFFFF);
            // Depth direction from the projection: is a nearer point smaller or larger in depth?
            const float* p = s_proj;
            auto ndcZ = [&](float z) { return (p[10] * z + p[14]) / (p[11] * z + p[15]); };
            const bool reversed = ndcZ(-2.f) > ndcZ(-50.f);
            if (!s_depthTris.empty())
            {
                ctx->OMSetDepthStencilState(test ? (reversed ? s_depthGreater : s_depthLess) : s_depthOff, 0);
                ctx->Draw(static_cast<UINT>(s_depthTris.size()), 0);
            }
            if (!s_xrayTris.empty())
            {
                ctx->OMSetDepthStencilState(s_depthOff, 0);
                ctx->Draw(static_cast<UINT>(s_xrayTris.size()), static_cast<UINT>(s_depthTris.size()));
            }
            saved.Restore(ctx);
            ctx->OMSetRenderTargets(1, &rtv, dsv); // whatever the game had bound (may be nothing)
            if (s_overlayReady && s_ovResolved) ctx->ResolveSubresource(s_ovResolved, 0, s_ovTex, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        }
        SafeRelease(rtv);
        SafeRelease(dsv);
    }

    void Release()
    {
        SafeRelease(s_vs); SafeRelease(s_ps); SafeRelease(s_layout); SafeRelease(s_vb); SafeRelease(s_cb);
        SafeRelease(s_blend); SafeRelease(s_raster); SafeRelease(s_depthLess); SafeRelease(s_depthGreater); SafeRelease(s_depthOff);
        s_vbCapacity = 0;
        SafeRelease(s_ovSrv), SafeRelease(s_ovRtv), SafeRelease(s_ovTex), SafeRelease(s_ovResolved);
        SafeRelease(s_ovVs), SafeRelease(s_ovBlend);
        for (auto& p : s_ovPs) SafeRelease(p);
        s_overlayReady = false;
    }
}
