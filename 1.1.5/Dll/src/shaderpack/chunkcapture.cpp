#include "chunkcapture.h"
#include "chunkmesh.h"
#include "game.h"
#include "world.h"
#include "MinHook.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <map>
#include <string>
#include <unordered_map>
#include <cmath>
#include <vector>

void Log(const char* fmt, ...);

namespace ChunkCapture
{
    void (*g_countDrawIndexed)(ID3D11DeviceContext* ctx, UINT indexCount) = nullptr;
}

namespace
{
    using DrawIndexedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
    DrawIndexedFn oDrawIndexed = nullptr;
    void* s_target = nullptr;
    ID3D11Device* s_device = nullptr;
    ID3D11DeviceContext* s_context = nullptr;
    std::atomic<bool> s_inWorld = false;

    // ---- chunk recording ----
    bool s_wanted = false, s_wantedThisFrame = false;
    uint64_t s_frame = 0;
    std::vector<ChunkCapture::Draw> s_draws;
    float* s_originCpu = nullptr;      // the game's CPU copy of CHUNK_ORIGIN_AND_SCALE (written before each chunk draw)

    std::vector<ChunkCapture::EntityDraw> s_entities;
    bool s_handPass = false;
    float s_worldProj[16] = {};               // PROJ of this frame's chunk draws (kept from the last frame until then)
    bool s_haveWorldProj = false, s_worldProjFrame = false;
    std::atomic<bool> s_entityList{false}; // dev: log the next frame's entity draws
    int s_entityPass = ChunkCapture::kEntityBoth;
    bool s_wantPlayerShadow = false;
    bool s_wantForward = false, s_wantForwardNext = false; // record forward draws this frame / asked for the next
    struct EntityCpu
    {
        float* worldView = nullptr; float* light = nullptr; float* overlay = nullptr; float* change = nullptr; float* proj = nullptr;
        float *glintColor = nullptr, *uvOffset = nullptr, *uvRotation = nullptr, *uvScale = nullptr;
        bool tried = false;
    } s_entityCpu;

    template <class T> void SafeRelease(T*& p) { if (p) p->Release(), p = nullptr; }

    std::vector<ChunkCapture::ForwardDraw> s_forward;
    // Records are dropped at Present. If the game keeps drawing without presenting (minimised, suspended), the
    // lists and the per-draw buffer copies would grow without bound: past a frame's worth nothing more is recorded.
    bool Room() { return s_draws.size() + s_entities.size() + s_forward.size() < 40000; }
    // Constant buffer copies for the forward draws, by size; reused every frame (s_cbUsed counts this frame's).
    std::map<UINT, std::vector<ID3D11Buffer*>> s_cbPool;
    std::map<UINT, size_t> s_cbUsed;
    // Copies of dynamic vertex / index buffers (particles): the game maps them with DISCARD for later batches of
    // the same frame, so a replay bound to the game's buffer drew another batch's vertices (big solid squares
    // in the rain). Keyed by bind flags and size, reused every frame like the constant buffers.
    std::map<uint64_t, std::vector<ID3D11Buffer*>> s_bufPool;
    std::map<uint64_t, size_t> s_bufUsed;
    void ClearForward()
    {
        for (ChunkCapture::ForwardDraw& d : s_forward)
        {
            SafeRelease(d.layout), SafeRelease(d.vb), SafeRelease(d.ib), SafeRelease(d.vs), SafeRelease(d.ps);
            SafeRelease(d.blend), SafeRelease(d.depth);
            for (int i = 0; i < 4; ++i) SafeRelease(d.vsSrv[i]), SafeRelease(d.psSrv[i]), SafeRelease(d.vsSmp[i]), SafeRelease(d.psSmp[i]);
        }
        s_forward.clear();
        s_cbUsed.clear();
        s_bufUsed.clear();
    }
    void ReleaseCbPool()
    {
        for (auto& [size, v] : s_cbPool)
            for (ID3D11Buffer*& b : v) SafeRelease(b);
        s_cbPool.clear();
        s_cbUsed.clear();
        for (auto& [key, v] : s_bufPool)
            for (ID3D11Buffer*& b : v) SafeRelease(b);
        s_bufPool.clear();
        s_bufUsed.clear();
    }

    void ClearDraws()
    {
        ClearForward();
        for (ChunkCapture::EntityDraw& d : s_entities)
        {
            if (d.vb) d.vb->Release();
            if (d.ib) d.ib->Release();
            if (d.tex) d.tex->Release();
            if (d.tex1) d.tex1->Release();
            if (d.tex2) d.tex2->Release();
            if (d.vs) d.vs->Release();
            if (d.ps) d.ps->Release();
            if (d.layout) d.layout->Release();
            for (ID3D11SamplerState* s : d.samplers)
                if (s) s->Release();
        }
        s_entities.clear();
        for (ChunkCapture::Draw& d : s_draws)
        {
            if (d.vb) d.vb->Release();
            if (d.ib) d.ib->Release();
            if (d.atlas) d.atlas->Release();
        }
        s_draws.clear();
    }


    UINT BufferSize(ID3D11Buffer* b)
    {
        if (!b) return 0;
        D3D11_BUFFER_DESC d;
        b->GetDesc(&d);
        return d.ByteWidth;
    }

    // ---- depth before the translucent layer ----
    ID3D11Texture2D* s_preDepth = nullptr;
    ID3D11ShaderResourceView* s_preDepthSrv = nullptr;
    bool s_preDepthValid = false;
    ID3D11Texture2D *s_preColor = nullptr, *s_preColorMs = nullptr;
    ID3D11ShaderResourceView* s_preColorSrv = nullptr;
    bool s_preColorValid = false, s_preColorFailed = false;

    void CapturePreColor(ID3D11DeviceContext* c, ID3D11RenderTargetView* rtv)
    {
        ID3D11Resource* res = nullptr;
        rtv->GetResource(&res);
        ID3D11Texture2D* tex = nullptr;
        if (res) res->QueryInterface(IID_PPV_ARGS(&tex)), res->Release();
        if (!tex) return;
        D3D11_TEXTURE2D_DESC d;
        tex->GetDesc(&d);
        D3D11_RENDER_TARGET_VIEW_DESC rd;
        rtv->GetDesc(&rd);
        const DXGI_FORMAT fmt = rd.Format;
        if (s_preColor)
        {
            D3D11_TEXTURE2D_DESC o;
            s_preColor->GetDesc(&o);
            if (o.Width != d.Width || o.Height != d.Height || o.Format != fmt) SafeRelease(s_preColorSrv), SafeRelease(s_preColor), SafeRelease(s_preColorMs);
        }
        if (!s_preColor && d.ArraySize == 1 && !s_preColorFailed)
        {
            D3D11_TEXTURE2D_DESC n = d;
            n.Format = fmt, n.SampleDesc = {1, 0}, n.BindFlags = D3D11_BIND_SHADER_RESOURCE, n.MipLevels = 1, n.MiscFlags = 0, n.CPUAccessFlags = 0;
            n.Usage = D3D11_USAGE_DEFAULT;
            HRESULT hr = s_device->CreateTexture2D(&n, nullptr, &s_preColor);
            if (SUCCEEDED(hr)) hr = s_device->CreateShaderResourceView(s_preColor, nullptr, &s_preColorSrv);
            bool ok = SUCCEEDED(hr);
            if (ok && d.SampleDesc.Count > 1)
            {
                D3D11_TEXTURE2D_DESC m = d;
                m.BindFlags = D3D11_BIND_RENDER_TARGET, m.MiscFlags = 0, m.CPUAccessFlags = 0, m.Usage = D3D11_USAGE_DEFAULT, m.MipLevels = 1;
                hr = s_device->CreateTexture2D(&m, nullptr, &s_preColorMs);
                ok = SUCCEEDED(hr);
            }
            if (!ok) SafeRelease(s_preColorSrv), SafeRelease(s_preColor), SafeRelease(s_preColorMs), s_preColorFailed = true;
            Log("chunkcapture: pre-translucent colour %ux%u x%u format %d (texture format %d)%s %08X", d.Width, d.Height, d.SampleDesc.Count, (int)fmt,
                (int)d.Format, ok ? "" : " (failed)", (unsigned)hr);
        }
        if (s_preColor)
        {
            // Resolving needs a copy: the game keeps drawing into its target.
            if (d.SampleDesc.Count > 1) c->CopyResource(s_preColorMs, tex), c->ResolveSubresource(s_preColor, 0, s_preColorMs, 0, fmt);
            else c->CopyResource(s_preColor, tex);
            s_preColorValid = true;
        }
        tex->Release();
    }

    // Copies the bound depth buffer into tex/srv (typeless storage, typed view, multisampled when the source is).
    bool CopyBoundDepth(ID3D11DeviceContext* c, ID3D11DepthStencilView* dsv, ID3D11Texture2D*& outTex, ID3D11ShaderResourceView*& outSrv,
                        const char* what)
    {
        ID3D11Resource* res = nullptr;
        dsv->GetResource(&res);
        ID3D11Texture2D* tex = nullptr;
        if (res) res->QueryInterface(IID_PPV_ARGS(&tex)), res->Release();
        if (!tex) return false;
        D3D11_TEXTURE2D_DESC d;
        tex->GetDesc(&d);
        DXGI_FORMAT storage = DXGI_FORMAT_UNKNOWN, view = DXGI_FORMAT_UNKNOWN;
        switch (d.Format)
        {
        case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_R24G8_TYPELESS: storage = DXGI_FORMAT_R24G8_TYPELESS, view = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; break;
        case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_R32_TYPELESS: storage = DXGI_FORMAT_R32_TYPELESS, view = DXGI_FORMAT_R32_FLOAT; break;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: case DXGI_FORMAT_R32G8X24_TYPELESS:
            storage = DXGI_FORMAT_R32G8X24_TYPELESS, view = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; break;
        case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_R16_TYPELESS: storage = DXGI_FORMAT_R16_TYPELESS, view = DXGI_FORMAT_R16_UNORM; break;
        default: break;
        }
        bool ok = storage != DXGI_FORMAT_UNKNOWN && d.ArraySize == 1;
        if (ok && outTex)
        {
            D3D11_TEXTURE2D_DESC o;
            outTex->GetDesc(&o);
            if (o.Width != d.Width || o.Height != d.Height || o.SampleDesc.Count != d.SampleDesc.Count || o.Format != storage)
                SafeRelease(outSrv), SafeRelease(outTex);
        }
        if (ok && !outTex)
        {
            D3D11_TEXTURE2D_DESC n = d;
            n.Format = storage, n.BindFlags = D3D11_BIND_SHADER_RESOURCE, n.MipLevels = 1, n.MiscFlags = 0, n.CPUAccessFlags = 0, n.Usage = D3D11_USAGE_DEFAULT;
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = view;
            sv.ViewDimension = d.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1;
            ok = SUCCEEDED(s_device->CreateTexture2D(&n, nullptr, &outTex)) && SUCCEEDED(s_device->CreateShaderResourceView(outTex, &sv, &outSrv));
            if (!ok) SafeRelease(outSrv), SafeRelease(outTex);
            Log("chunkcapture: %s depth %ux%u x%u format %d%s", what, d.Width, d.Height, d.SampleDesc.Count, (int)d.Format, ok ? "" : " (failed)");
        }
        if (ok) c->CopyResource(outTex, tex);
        tex->Release();
        return ok;
    }

    void CapturePreTranslucent(ID3D11DeviceContext* c)
    {
        ID3D11DepthStencilView* dsv = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        c->OMGetRenderTargets(1, &rtv, &dsv);
        if (rtv) CapturePreColor(c, rtv), rtv->Release();
        if (!dsv) return;
        s_preDepthValid = CopyBoundDepth(c, dsv, s_preDepth, s_preDepthSrv, "pre-translucent");
        dsv->Release();
    }

    // ---- depth of everything but terrain (entities, block entities, hand) ----
    // Entities are drawn before and after the chunks (probe: entity state, chunks, sky, cutout chunks, water,
    // particles, entity state again), so no single moment separates them. Instead every other world draw that
    // writes depth is issued a second time into our own depth buffer (no colour target, same shaders, so alpha
    // tested parts stay right). Single sample, pixel centres.
    ID3D11Texture2D* s_entityDepth = nullptr;
    ID3D11ShaderResourceView* s_entityDepthSrv = nullptr;
    ID3D11DepthStencilView* s_entityDsv = nullptr;
    bool s_entityDepthValid = false;

    bool OtherWritesDepth(ID3D11DeviceContext* c)
    {
        ID3D11DepthStencilState* ds = nullptr;
        UINT ref = 0;
        c->OMGetDepthStencilState(&ds, &ref);
        if (!ds) return false;
        D3D11_DEPTH_STENCIL_DESC d;
        ds->GetDesc(&d);
        ds->Release();
        return d.DepthEnable && d.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
    }

    void OtherDraw(ID3D11DeviceContext* c, UINT count, UINT start, INT base)
    {
        if (!OtherWritesDepth(c)) return;
        ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ID3D11DepthStencilView* dsv = nullptr;
        c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        auto release = [&] {
            for (ID3D11RenderTargetView*& r : rtvs) SafeRelease(r);
            SafeRelease(dsv);
        };
        if (!dsv) return release();
        D3D11_TEXTURE2D_DESC d{};
        {
            ID3D11Resource* res = nullptr;
            dsv->GetResource(&res);
            ID3D11Texture2D* tex = nullptr;
            if (res) res->QueryInterface(IID_PPV_ARGS(&tex)), res->Release();
            if (!tex) return release();
            tex->GetDesc(&d);
            tex->Release();
        }
        if (s_entityDepth)
        {
            D3D11_TEXTURE2D_DESC o;
            s_entityDepth->GetDesc(&o);
            if (o.Width != d.Width || o.Height != d.Height) SafeRelease(s_entityDsv), SafeRelease(s_entityDepthSrv), SafeRelease(s_entityDepth);
        }
        if (!s_entityDepth)
        {
            D3D11_TEXTURE2D_DESC n{d.Width, d.Height, 1, 1, DXGI_FORMAT_R32_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
            D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
            dv.Format = DXGI_FORMAT_D32_FLOAT, dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = DXGI_FORMAT_R32_FLOAT, sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
            const bool ok = SUCCEEDED(s_device->CreateTexture2D(&n, nullptr, &s_entityDepth)) &&
                            SUCCEEDED(s_device->CreateDepthStencilView(s_entityDepth, &dv, &s_entityDsv)) &&
                            SUCCEEDED(s_device->CreateShaderResourceView(s_entityDepth, &sv, &s_entityDepthSrv));
            Log("chunkcapture: entity depth %ux%u%s", d.Width, d.Height, ok ? "" : " (failed)");
            if (!ok) { SafeRelease(s_entityDsv), SafeRelease(s_entityDepthSrv), SafeRelease(s_entityDepth); return release(); }
        }
        if (!s_entityDepthValid) c->ClearDepthStencilView(s_entityDsv, D3D11_CLEAR_DEPTH, 1.f, 0), s_entityDepthValid = true;
        c->OMSetRenderTargets(0, nullptr, s_entityDsv);
        oDrawIndexed(c, count, start, base);
        c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        release();
    }

    // ---- persistent chunk meshes (shadow pass) ----
    // One entry per 16^3 chunk with all of its layers: whatever the game draws there replaces everything older.
    struct Kept
    {
        std::vector<ChunkCapture::Draw> draws; // references held
        size_t fresh = 0;       // of `draws`, recorded in the frame lastSeen
        double world[3] = {};
        uint64_t lastSeen = 0;
        uint64_t dropped = 0;   // frame the game was first found without the mesh, 0 = it still has it
        unsigned turn = 0;      // which of 16 frames looks whether the game still has it
    };
    std::unordered_map<int64_t, Kept> s_kept; // by PlaceKey
    std::vector<Kept*> s_seen;                // drawn this frame
    uint64_t s_keptUsed = 0;                  // last frame that asked for them
    std::vector<ChunkCapture::Draw> s_nearby;
    double s_camera[3] = {};
    bool s_cameraValid = false;
    float* s_viewPosCpu = nullptr;
    float* s_worldViewCpu = nullptr;
    float s_toCamera[3] = {}; // eye-relative -> camera-relative (third person: the camera sits behind the eye)

    // CHUNK_ORIGIN_AND_SCALE is relative to VIEW_POS (the player's eye); WORLDVIEW = R * p + t carries the eye ->
    // camera offset in t (z -4 in third person, ~0.05 in first). Camera-relative position = p + R^T t.
    bool CameraOffset(float* out)
    {
        if (!s_worldViewCpu)
        {
            const uintptr_t c = Game::FindShaderConstant("WorldConstants", "WORLDVIEW");
            if (!c || !Game::Read(c + 0x40, s_worldViewCpu) || !s_worldViewCpu) return s_worldViewCpu = nullptr, false;
        }
        float m[16];
        if (!Game::Read(s_worldViewCpu, m, 64)) return false;
        for (int i = 0; i < 3; ++i) out[i] = m[i * 4 + 0] * m[12] + m[i * 4 + 1] * m[13] + m[i * 4 + 2] * m[14];
        return true;
    }

    void AddRefDraw(ChunkCapture::Draw& d)
    {
        if (d.vb) d.vb->AddRef();
        if (d.ib) d.ib->AddRef();
        if (d.atlas) d.atlas->AddRef();
    }
    void ReleaseDraw(ChunkCapture::Draw& d)
    {
        if (d.vb) d.vb->Release();
        if (d.ib) d.ib->Release();
        if (d.atlas) d.atlas->Release();
    }

    // The eye position CHUNK_ORIGIN_AND_SCALE is relative to.
    bool ViewPos(double* out)
    {
        if (!s_viewPosCpu)
        {
            const uintptr_t c = Game::FindShaderConstant("PerFrameConstants", "VIEW_POS");
            if (!c || !Game::Read(c + 0x40, s_viewPosCpu) || !s_viewPosCpu) return s_viewPosCpu = nullptr, false;
        }
        float v[3];
        if (!Game::Read(s_viewPosCpu, v, 12)) return false;
        out[0] = v[0], out[1] = v[1], out[2] = v[2];
        return true;
    }

    int64_t PlaceKey(const double* w)
    {
        const int64_t x = (int64_t)std::floor(w[0] / 8 + 0.5), y = (int64_t)std::floor(w[1] / 8 + 0.5), z = (int64_t)std::floor(w[2] / 8 + 0.5);
        return ((x & 0xFFFFF) << 42) ^ ((y & 0xFFF) << 30) ^ ((z & 0xFFFFF) << 8);
    }

    void ClearKept()
    {
        for (auto& [place, k] : s_kept)
            for (ChunkCapture::Draw& d : k.draws) ReleaseDraw(d);
        s_kept.clear(), s_nearby.clear();
    }

    // Squared distance of a chunk's centre from the camera.
    double Distance2(const double* world)
    {
        double d2 = 0;
        for (int i = 0; i < 3; ++i) { const double v = world[i] + 8 - s_camera[i]; d2 += v * v; }
        return d2;
    }

    // Rebuilt or unloaded while out of view: the game has let go of the vertex buffer, only our references are left.
    // The new mesh is usually drawn a few frames later. The old one waits for it, else the shadow would blink.
    bool Gone(Kept& k)
    {
        ID3D11Buffer* vb = k.draws.front().vb; // one buffer for all layers of a chunk
        ULONG ours = ChunkMesh::Holds(vb) ? 1 : 0;
        for (const ChunkCapture::Draw& d : k.draws) ours += d.vb == vb;
        vb->AddRef();
        if (vb->Release() > ours) return k.dropped = 0, false;
        if (!k.dropped) k.dropped = s_frame;
        return s_frame - k.dropped >= 32;
    }

    // Merges this frame's draws into the kept set.
    void MergeKept(double limit)
    {
        s_seen.clear();
        for (const ChunkCapture::Draw& d : s_draws)
        {
            double world[3];
            for (int i = 0; i < 3; ++i) world[i] = d.origin[i] + s_camera[i];
            if (Distance2(world) > limit * limit) continue;
            Kept& k = s_kept[PlaceKey(world)];
            if (k.draws.empty()) k.turn = s_kept.size() % 16;
            if (k.lastSeen != s_frame) k.lastSeen = s_frame, k.fresh = 0, k.dropped = 0, s_seen.push_back(&k);
            memcpy(k.world, world, sizeof world);
            if (k.fresh == k.draws.size()) k.draws.push_back(d), AddRefDraw(k.draws.back());
            else if (ChunkCapture::Draw& old = k.draws[k.fresh]; old.vb == d.vb && old.ib == d.ib && old.atlas == d.atlas) old = d;
            else ReleaseDraw(old), old = d, AddRefDraw(old);
            ++k.fresh;
        }
        for (Kept* k : s_seen) // layers the chunk no longer has
            for (; k->draws.size() > k->fresh; k->draws.pop_back()) ReleaseDraw(k->draws.back());
    }

    bool OriginCpu(float* out)
    {
        if (!s_originCpu)
        {
            const uintptr_t c = Game::FindShaderConstant("RenderChunkConstants", "CHUNK_ORIGIN_AND_SCALE");
            if (!c || !Game::Read(c + 0x40, s_originCpu) || !s_originCpu) return s_originCpu = nullptr, false;
        }
        return Game::Read(s_originCpu, out, 16);
    }

    // CPU copies of the entity constants (the game writes them before each draw, then uploads).
    bool EntityConstantsCpu()
    {
        EntityCpu& e = s_entityCpu;
        if (e.tried) return e.worldView && e.light && e.overlay;
        e.tried = true;
        auto find = [](const char* buffer, const char* name) -> float* {
            float* p = nullptr;
            const uintptr_t c = Game::FindShaderConstant(buffer, name);
            return c && Game::Read(c + 0x40, p) ? p : nullptr;
        };
        e.worldView = find("WorldConstants", "WORLDVIEW");
        e.light = find("EntityConstants", "TILE_LIGHT_COLOR");
        e.overlay = find("EntityConstants", "OVERLAY_COLOR");
        e.change = find("EntityConstants", "CHANGE_COLOR");
        e.proj = find("WorldConstants", "PROJ");
        e.glintColor = find("EntityConstants", "GLINT_COLOR");
        e.uvOffset = find("EntityConstants", "UV_OFFSET");
        e.uvRotation = find("EntityConstants", "UV_ROTATION");
        e.uvScale = find("EntityConstants", "GLINT_UV_SCALE");
        Log("chunkcapture: entity constants %p %p %p %p", (void*)e.worldView, (void*)e.light, (void*)e.overlay, (void*)e.change);
        return e.worldView && e.light && e.overlay;
    }

    // An opaque, depth-writing entity material draw (see ChunkCapture::EntityDraw): recorded (the caller still
    // draws it into the entity depth).
    void RecordEntity(ID3D11DeviceContext* c, UINT count, UINT start, INT base, ID3D11Buffer* cb0)
    {
        if (BufferSize(cb0) != 112) return;
        ID3D11Buffer* vb = nullptr;
        UINT stride = 0, vbOffset = 0;
        c->IAGetVertexBuffers(0, 1, &vb, &stride, &vbOffset);
        if (!vb) return;
        if (stride != 16 && stride != 20) { vb->Release(); return; }
        D3D11_PRIMITIVE_TOPOLOGY topo{};
        c->IAGetPrimitiveTopology(&topo);
        ID3D11Buffer* cb2 = nullptr;
        c->VSGetConstantBuffers(2, 1, &cb2);
        const bool world = BufferSize(cb2) == 256;
        SafeRelease(cb2);
        if (topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST || !world || !EntityConstantsCpu()) { vb->Release(); return; }
        {
            ID3D11BlendState* bs = nullptr;
            FLOAT f[4];
            UINT m;
            c->OMGetBlendState(&bs, f, &m);
            bool blend = false;
            if (bs) { D3D11_BLEND_DESC bd; bs->GetDesc(&bd); blend = bd.RenderTarget[0].BlendEnable != 0; bs->Release(); }
            if (blend) { vb->Release(); return; } // glint, translucent layers: the game's pixels stay
        }
        ChunkCapture::EntityDraw d;
        d.vb = vb, d.vbOffset = vbOffset, d.stride = stride, d.count = count, d.start = start, d.base = base;
        d.pass = s_entityPass;
        c->IAGetIndexBuffer(&d.ib, &d.ibFormat, &d.ibOffset);
        {
            ID3D11ShaderResourceView* srv[3] = {};
            c->PSGetShaderResources(0, 3, srv);
            d.tex = srv[0], d.tex1 = srv[1], d.tex2 = srv[2];
        }
        if (!d.ib || !d.tex || !Game::Read(s_entityCpu.worldView, d.worldView, 64) || !Game::Read(s_entityCpu.light, d.light, 16) ||
            !Game::Read(s_entityCpu.overlay, d.overlay, 16))
        {
            SafeRelease(d.vb), SafeRelease(d.ib), SafeRelease(d.tex), SafeRelease(d.tex1), SafeRelease(d.tex2);
            return;
        }
        c->VSGetShader(&d.vs, nullptr, nullptr);
        c->PSGetShader(&d.ps, nullptr, nullptr);
        c->IAGetInputLayout(&d.layout);
        c->PSGetSamplers(0, 3, d.samplers);
        if (!s_entityCpu.change || !Game::Read(s_entityCpu.change, d.change, 16)) d.change[0] = d.change[1] = d.change[2] = d.change[3] = 0;
        if (s_entityCpu.proj) Game::Read(s_entityCpu.proj, d.proj, 64);
        if (d.tex1 && s_entityCpu.glintColor && s_entityCpu.uvOffset && s_entityCpu.uvRotation && s_entityCpu.uvScale)
        {
            ID3D11Resource* r = nullptr;
            d.tex1->GetResource(&r);
            D3D11_TEXTURE2D_DESC td{};
            if (r) static_cast<ID3D11Texture2D*>(r)->GetDesc(&td), r->Release();
            if (td.Width == 128 && td.Height == 128 && Game::Read(s_entityCpu.glintColor, d.glintColor, 16) &&
                Game::Read(s_entityCpu.uvOffset, d.glintUv, 8) && Game::Read(s_entityCpu.uvRotation, d.glintUv + 2, 8) &&
                Game::Read(s_entityCpu.uvScale, d.glintUv + 4, 8))
                d.glint = d.glintColor[0] + d.glintColor[1] + d.glintColor[2] > 0.001f;
        }
        // The first person hand and its item (both hand passes, also the one without a depth clear before it):
        // drawn with the hand's own projection (a far plane; the world's has none). Not part of the world: the
        // hand pass (gbuffers_hand) only. Anything else after the hand's depth clear is unknown: left to the game.
        const bool hand = s_haveWorldProj && (std::fabs(d.proj[10] - s_worldProj[10]) > 2e-6f || std::fabs(d.proj[14] - s_worldProj[14]) > 2e-6f);
        if (hand && d.pass == ChunkCapture::kEntityBoth) d.pass = ChunkCapture::kEntityHand;
        if ((hand && d.pass != ChunkCapture::kEntityHand) || (!hand && s_handPass))
        {
            SafeRelease(d.vb), SafeRelease(d.ib), SafeRelease(d.tex), SafeRelease(d.tex1), SafeRelease(d.tex2);
            SafeRelease(d.vs), SafeRelease(d.ps), SafeRelease(d.layout);
            for (ID3D11SamplerState*& s : d.samplers) SafeRelease(s);
            return;
        }
        ID3D11RasterizerState* rs = nullptr;
        c->RSGetState(&rs);
        if (rs)
        {
            D3D11_RASTERIZER_DESC rd;
            rs->GetDesc(&rd);
            d.cull = rd.CullMode == D3D11_CULL_NONE ? 0 : (rd.CullMode == D3D11_CULL_BACK ? 1 : 2) | (rd.FrontCounterClockwise ? 4 : 0);
            rs->Release();
        }
        s_entities.push_back(d);
    }

    // A pool buffer of `size` bytes for this frame's forward draws.
    ID3D11Buffer* PoolCb(UINT size)
    {
        std::vector<ID3D11Buffer*>& v = s_cbPool[size];
        size_t& used = s_cbUsed[size];
        if (used == v.size())
        {
            D3D11_BUFFER_DESC bd{size, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
            ID3D11Buffer* b = nullptr;
            if (!s_device || FAILED(s_device->CreateBuffer(&bd, nullptr, &b))) return nullptr;
            v.push_back(b);
        }
        return v[used++];
    }

    // WorldConstants (256 bytes) from the game's CPU copies with WORLDVIEWPROJ and PROJ flipped vertically.
    struct WorldCpu { float* m[4] = {}; uint32_t offset[4] = {}; bool tried = false; } s_worldCpu;
    bool FlippedWorldConstants(float (&out)[64])
    {
        static const char* kNames[4] = {"WORLDVIEWPROJ", "WORLD", "WORLDVIEW", "PROJ"};
        WorldCpu& w = s_worldCpu;
        if (!w.tried)
        {
            w.tried = true;
            for (int i = 0; i < 4; ++i)
            {
                const uintptr_t k = Game::FindShaderConstant("WorldConstants", kNames[i]);
                if (!k || !Game::Read(k + 0x40, w.m[i])) w.m[i] = nullptr;
                w.offset[i] = Game::ShaderConstantOffset("WorldConstants", kNames[i]);
            }
            Log("chunkcapture: world constants %p %p %p %p (offsets %u %u %u %u)", (void*)w.m[0], (void*)w.m[1], (void*)w.m[2], (void*)w.m[3],
                w.offset[0], w.offset[1], w.offset[2], w.offset[3]);
        }
        memset(out, 0, sizeof out);
        for (int i = 0; i < 4; ++i)
        {
            if (!w.m[i] || w.offset[i] + 64 > sizeof out) return false;
            float* m = out + w.offset[i] / 4;
            if (!Game::Read(w.m[i], m, 64)) return false;
            if (i == 0 || i == 3) m[1] = -m[1], m[5] = -m[5], m[9] = -m[9], m[13] = -m[13]; // clip y (column-major row 1)
        }
        return true;
    }

    // `b` (a reference the caller owns) replaced by a copy of its current contents when the game rewrites it
    // during the frame (D3D11_USAGE_DYNAMIC); the copy comes from the per-frame pool, AddRef'd like `b` was.
    // False = no copy possible (the draw is skipped rather than replayed with the wrong vertices).
    bool SnapshotDynamic(ID3D11DeviceContext* c, ID3D11Buffer*& b)
    {
        if (!b) return true;
        D3D11_BUFFER_DESC bd;
        b->GetDesc(&bd);
        if (bd.Usage != D3D11_USAGE_DYNAMIC) return true;
        if (bd.ByteWidth > (16u << 20)) return false;
        const UINT bind = bd.BindFlags & (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER);
        const uint64_t key = (uint64_t)bind << 32 | bd.ByteWidth;
        std::vector<ID3D11Buffer*>& v = s_bufPool[key];
        size_t& used = s_bufUsed[key];
        if (used == v.size())
        {
            D3D11_BUFFER_DESC cd{bd.ByteWidth, D3D11_USAGE_DEFAULT, bind, 0, 0, 0};
            ID3D11Buffer* copy = nullptr;
            if (!s_device || FAILED(s_device->CreateBuffer(&cd, nullptr, &copy))) return false;
            v.push_back(copy);
        }
        ID3D11Buffer* copy = v[used++];
        c->CopyResource(copy, b);
        copy->AddRef();
        b->Release();
        b = copy;
        return true;
    }

    // A blended particle-material draw (see ChunkCapture::ForwardDraw).
    void RecordForward(ID3D11DeviceContext* c, UINT count, UINT start, INT base, ID3D11Buffer* cb0)
    {
        if (s_handPass || BufferSize(cb0) != 48) return;
        ID3D11BlendState* bs = nullptr;
        float factor[4];
        UINT mask;
        c->OMGetBlendState(&bs, factor, &mask);
        D3D11_BLEND_DESC bd{};
        if (bs) bs->GetDesc(&bd);
        if (!bs || !bd.RenderTarget[0].BlendEnable) return SafeRelease(bs);
        ChunkCapture::ForwardDraw d;
        d.blend = bs, memcpy(d.blendFactor, factor, sizeof factor), d.sampleMask = mask;
        c->IAGetVertexBuffers(0, 1, &d.vb, &d.stride, &d.vbOffset);
        c->IAGetIndexBuffer(&d.ib, &d.ibFormat, &d.ibOffset);
        c->IAGetPrimitiveTopology(&d.topology);
        c->IAGetInputLayout(&d.layout);
        c->VSGetShader(&d.vs, nullptr, nullptr);
        c->PSGetShader(&d.ps, nullptr, nullptr);
        ID3D11GeometryShader* gs = nullptr;
        c->GSGetShader(&gs, nullptr, nullptr);
        const bool hasGs = gs != nullptr;
        SafeRelease(gs);
        c->OMGetDepthStencilState(&d.depth, &d.stencilRef);
        d.count = count, d.start = start, d.base = base;
        bool ok = !hasGs && d.vb && d.stride == 16 && d.ib && d.vs && d.ps && d.layout;
        ok = ok && SnapshotDynamic(c, d.vb) && SnapshotDynamic(c, d.ib);
        for (int stage = 0; stage < 2 && ok; ++stage)
        {
            ID3D11Buffer* cbs[4] = {};
            if (stage) c->PSGetConstantBuffers(0, 4, cbs);
            else c->VSGetConstantBuffers(0, 4, cbs);
            for (int i = 0; i < 4; ++i)
            {
                if (!cbs[i]) continue;
                const UINT size = BufferSize(cbs[i]);
                ID3D11Buffer* copy = size ? PoolCb(size) : nullptr;
                if (!copy) ok = false;
                else if (size == 256)
                {
                    float world[64];
                    if (FlippedWorldConstants(world)) c->UpdateSubresource(copy, 0, nullptr, world, 0, 0);
                    else ok = false;
                }
                else c->CopyResource(copy, cbs[i]);
                (stage ? d.psCb : d.vsCb)[i] = copy;
                cbs[i]->Release();
            }
        }
        if (!ok)
        {
            s_forward.push_back(d); // released with the rest
            ChunkCapture::ForwardDraw& last = s_forward.back();
            SafeRelease(last.layout), SafeRelease(last.vb), SafeRelease(last.ib), SafeRelease(last.vs), SafeRelease(last.ps);
            SafeRelease(last.blend), SafeRelease(last.depth);
            s_forward.pop_back();
            return;
        }
        c->VSGetShaderResources(0, 4, d.vsSrv), c->PSGetShaderResources(0, 4, d.psSrv);
        c->VSGetSamplers(0, 4, d.vsSmp), c->PSGetSamplers(0, 4, d.psSmp);
        s_forward.push_back(d);
    }

    // The game's terrain layers (SetLayer). 0, 2, 3 and 10..12 are opaque.
    enum Layer
    {
        kNoLayer = -1,
        kPortal = 1,
        kAlpha = 4, kAlphaSeasons = 6, // 4..6: alpha-tested
        kBlend = 7, kWater = 8,
        kWaterStencil = 9, // the water again while the eye is below it: writes the stencil only
        kDistant = 10,     // from here on
    };
    int s_layer = kNoLayer;
    bool s_layersKnown = false; // SetLayer has been called: anything drawn outside a layer isn't terrain

    // What all draws of one layer share (the game sets its material and texture once), read at the first of them.
    struct Run
    {
        bool read = false;
        ID3D11ShaderResourceView* atlas = nullptr; // referenced
        bool translucent = false, water = false, cutout = false, distant = false, portal = false;
        int cull = 0;
    } s_run;

    void EndRun()
    {
        SafeRelease(s_run.atlas);
        s_run = {};
    }

    void ReadRun(ID3D11DeviceContext* c)
    {
        s_run.read = true;
        c->PSGetShaderResources(0, 1, &s_run.atlas);
        ID3D11RasterizerState* rs = nullptr;
        c->RSGetState(&rs);
        D3D11_RASTERIZER_DESC rd{};
        rd.CullMode = D3D11_CULL_BACK; // the default state
        if (rs) rs->GetDesc(&rd), rs->Release();
        s_run.cull = rd.CullMode == D3D11_CULL_NONE ? 0 : (rd.CullMode == D3D11_CULL_BACK ? 1 : 2) | (rd.FrontCounterClockwise ? 4 : 0);
        if (s_layer != kNoLayer)
        {
            s_run.portal = s_layer == kPortal;
            s_run.water = s_layer == kWater;
            s_run.translucent = s_run.portal || s_run.water || s_layer == kBlend;
            s_run.cutout = s_layer >= kAlpha && s_layer <= kAlphaSeasons;
            s_run.distant = s_layer >= kDistant;
            return;
        }
        // Without the hook: blending from the blend state (the portal's is One / SourceAlpha), water by its depth bias,
        // and for the rest a guess that also takes near opaque chunks for alpha-tested ones: materials without fog
        // have the 256-byte WorldConstants in VS slot 1, those with fog 48 bytes of PerFrameConstants.
        ID3D11BlendState* bs = nullptr;
        FLOAT factor[4];
        UINT mask;
        c->OMGetBlendState(&bs, factor, &mask);
        if (bs)
        {
            D3D11_BLEND_DESC bd;
            bs->GetDesc(&bd);
            bs->Release();
            const auto& rt = bd.RenderTarget[0];
            s_run.translucent = rt.BlendEnable != 0;
            s_run.portal = rt.BlendEnable && rt.SrcBlend == D3D11_BLEND_ONE && rt.DestBlend == D3D11_BLEND_SRC_ALPHA;
        }
        s_run.water = s_run.translucent && rd.DepthBias != 0;
        ID3D11Buffer* cb1 = nullptr;
        c->VSGetConstantBuffers(1, 1, &cb1);
        s_run.cutout = !s_run.translucent && BufferSize(cb1) > 48;
        s_run.distant = !s_run.translucent && !s_run.cutout;
        SafeRelease(cb1);
    }

    void RecordChunk(ID3D11DeviceContext* c, UINT count, UINT start, INT base)
    {
        if (s_layer == kWaterStencil) return;
        ChunkCapture::Draw d;
        UINT stride = 0;
        c->IAGetVertexBuffers(0, 1, &d.vb, &stride, &d.vbOffset);
        c->IAGetIndexBuffer(&d.ib, &d.ibFormat, &d.ibOffset);
        if (!d.vb || !d.ib || stride != 20 || !OriginCpu(d.origin)) return ReleaseDraw(d);
        if (!s_worldProjFrame && EntityConstantsCpu() && s_entityCpu.proj && Game::Read(s_entityCpu.proj, s_worldProj, 64))
            s_worldProjFrame = s_haveWorldProj = true; // the world camera's projection (entities compare against it)
        if (s_draws.empty())
        {
            s_cameraValid = ViewPos(s_camera);
            if (!CameraOffset(s_toCamera)) s_toCamera[0] = s_toCamera[1] = s_toCamera[2] = 0;
            for (int i = 0; i < 3; ++i) s_camera[i] -= s_toCamera[i]; // the camera's world position
        }
        for (int i = 0; i < 3; ++i) d.origin[i] += s_toCamera[i];
        d.count = count, d.start = start, d.base = base;
        if (!s_run.read) ReadRun(c);
        if ((d.atlas = s_run.atlas)) d.atlas->AddRef();
        d.translucent = s_run.translucent, d.water = s_run.water, d.cutout = s_run.cutout, d.distant = s_run.distant;
        d.portal = s_run.portal, d.cull = s_run.cull;
        if (d.translucent && !s_preDepthValid) CapturePreTranslucent(c);
        s_draws.push_back(d);
    }

    // Without the hook: terrain = 16 bytes of RenderChunkConstants in VS slot 0 and 20-byte vertices.
    bool LooksLikeChunk(ID3D11DeviceContext* c, ID3D11Buffer* cb)
    {
        if (BufferSize(cb) != 16) return false;
        ID3D11Buffer* vb = nullptr;
        UINT stride = 0, offset = 0;
        c->IAGetVertexBuffers(0, 1, &vb, &stride, &offset);
        SafeRelease(vb);
        return stride == 20;
    }

    void RecordDraw(ID3D11DeviceContext* c, UINT count, UINT start, INT base)
    {
        if (s_layer != kNoLayer) return RecordChunk(c, count, start, base);
        ID3D11Buffer* cb = nullptr;
        c->VSGetConstantBuffers(0, 1, &cb);
        if (!cb) return OtherDraw(c, count, start, base);
        if (!s_layersKnown && LooksLikeChunk(c, cb))
        {
            cb->Release();
            RecordChunk(c, count, start, base);
            return EndRun(); // the next draw may be another layer's
        }
        if (OtherWritesDepth(c)) RecordEntity(c, count, start, base, cb);
        else if (s_wantForward) RecordForward(c, count, start, base, cb);
        cb->Release();
        OtherDraw(c, count, start, base);
    }

    // ---- probe ----
    std::atomic<int> s_probe = 0; // 1 = armed (next frame), 2 = recording this frame
    struct Group
    {
        int draws = 0;
        UINT stride = 0, ibFormat = 0, topology = 0, maxCount = 0;
        bool blend = false;
        std::string cbs;
    };
    std::map<std::string, Group> s_groups;
    // Draw order of the probed frame: runs of (state id, count) with the state described once.
    std::map<std::string, int> s_seqIds;
    std::vector<std::pair<int, int>> s_seq;

    void SequenceAdd(ID3D11DeviceContext* c, const char* call, UINT count, UINT stride)
    {
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        ID3D11BlendState* bs = nullptr;
        ID3D11DepthStencilState* ds = nullptr;
        FLOAT f[4];
        UINT m, ref;
        c->VSGetShader(&vs, nullptr, nullptr), c->PSGetShader(&ps, nullptr, nullptr);
        c->OMGetRenderTargets(1, &rtv, &dsv);
        c->OMGetBlendState(&bs, f, &m);
        c->OMGetDepthStencilState(&ds, &ref);
        bool blend = false, depthWrite = false, depthTest = false;
        if (bs) { D3D11_BLEND_DESC d; bs->GetDesc(&d); blend = d.RenderTarget[0].BlendEnable; bs->Release(); }
        if (ds) { D3D11_DEPTH_STENCIL_DESC d; ds->GetDesc(&d); depthTest = d.DepthEnable; depthWrite = d.DepthWriteMask != 0; ds->Release(); }
        ID3D11Buffer* cb0 = nullptr;
        c->VSGetConstantBuffers(0, 1, &cb0);
        UINT cb0Size = 0;
        if (cb0) { D3D11_BUFFER_DESC d; cb0->GetDesc(&d); cb0Size = d.ByteWidth; cb0->Release(); }
        char key[256];
        snprintf(key, sizeof key, "%s vs %p ps %p stride %u cb0 %u rtv %p dsv %p blend %d ztest %d zwrite %d", call, (void*)vs, (void*)ps, stride,
                 cb0Size, (void*)rtv, (void*)dsv, blend, depthTest, depthWrite);
        if (vs) vs->Release();
        if (ps) ps->Release();
        if (rtv) rtv->Release();
        if (dsv) dsv->Release();
        auto it = s_seqIds.emplace(key, (int)s_seqIds.size()).first;
        if (!s_seq.empty() && s_seq.back().first == it->second) ++s_seq.back().second;
        else s_seq.push_back({it->second, 1});
        (void)count;
    }
    int s_dumped = 0;



    // Reads a range of a GPU buffer (stalls: probe only).
    bool ReadBuffer(ID3D11Buffer* buf, UINT offset, UINT bytes, std::string& out)
    {
        const UINT size = BufferSize(buf);
        if (!buf || offset >= size) return false;
        bytes = std::min(bytes, size - offset);
        D3D11_BUFFER_DESC sd{bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
        ID3D11Buffer* staging = nullptr;
        if (FAILED(s_device->CreateBuffer(&sd, nullptr, &staging))) return false;
        D3D11_BOX box{offset, 0, 0, offset + bytes, 1, 1};
        s_context->CopySubresourceRegion(staging, 0, 0, 0, 0, buf, 0, &box);
        D3D11_MAPPED_SUBRESOURCE m;
        const bool ok = SUCCEEDED(s_context->Map(staging, 0, D3D11_MAP_READ, 0, &m));
        if (ok) out.assign(static_cast<const char*>(m.pData), bytes), s_context->Unmap(staging, 0);
        staging->Release();
        return ok;
    }

    void LogConstant(const char* buffer, const char* name, int floats)
    {
        const uintptr_t c = Game::FindShaderConstant(buffer, name);
        float* data = nullptr;
        float v[16] = {};
        if (!c || !Game::Read(c + 0x40, data) || !data || !Game::Read(data, v, floats * sizeof(float)))
        {
            Log("chunkprobe: %s.%s not readable", buffer, name);
            return;
        }
        std::string s;
        char t[32];
        for (int i = 0; i < floats; ++i) snprintf(t, sizeof t, "%s%.4g", i ? " " : "", v[i]), s += t;
        Log("chunkprobe: %s.%s = %s", buffer, name, s.c_str());
    }

    void ProbeDraw(ID3D11DeviceContext* c, UINT count, UINT start, INT base)
    {
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11InputLayout* layout = nullptr;
        ID3D11Buffer* vb = nullptr;
        UINT stride = 0, vbOffset = 0;
        ID3D11Buffer* ib = nullptr;
        DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
        UINT ibOffset = 0;
        D3D11_PRIMITIVE_TOPOLOGY topo{};
        ID3D11Buffer* cbs[4] = {};
        ID3D11BlendState* blendState = nullptr;
        FLOAT factor[4];
        UINT mask;
        c->VSGetShader(&vs, nullptr, nullptr);
        c->PSGetShader(&ps, nullptr, nullptr);
        c->IAGetInputLayout(&layout);
        c->IAGetVertexBuffers(0, 1, &vb, &stride, &vbOffset);
        c->IAGetIndexBuffer(&ib, &ibFormat, &ibOffset);
        c->IAGetPrimitiveTopology(&topo);
        c->VSGetConstantBuffers(0, 4, cbs);
        c->OMGetBlendState(&blendState, factor, &mask);
        bool blend = false;
        if (blendState)
        {
            D3D11_BLEND_DESC bd;
            blendState->GetDesc(&bd);
            blend = bd.RenderTarget[0].BlendEnable != 0;
        }
        char key[160];
        snprintf(key, sizeof key, "vs %p ps %p layout %p", (void*)vs, (void*)ps, (void*)layout);
        Group& g = s_groups[key];
        ++g.draws;
        SequenceAdd(c, "DrawIndexed", count, stride);
        g.stride = stride, g.ibFormat = ibFormat, g.topology = topo, g.blend = blend, g.maxCount = std::max(g.maxCount, count);
        g.cbs.clear();
        for (ID3D11Buffer* b : cbs) g.cbs += std::to_string(BufferSize(b)) + " ";

        // One chunk-looking draw (a 16-byte VS constant buffer = RenderChunkConstants): vertices and constants.
        const bool chunk = BufferSize(cbs[0]) == 16 && stride == 20;
        if (chunk && s_dumped < 3 && vb && ib && count >= 6)
        {
            ++s_dumped;
            for (int slot = 0; slot < 4; ++slot)
            {
                std::string cb;
                if (!ReadBuffer(cbs[slot], 0, BufferSize(cbs[slot]), cb)) continue;
                std::string fl;
                char t[24];
                for (size_t k = 0; k + 4 <= cb.size(); k += 4)
                {
                    float f;
                    memcpy(&f, cb.data() + k, 4);
                    snprintf(t, sizeof t, "%.4g ", f), fl += t;
                }
                Log("chunkprobe: VS cb%d (%zu): %s", slot, cb.size(), fl.c_str());
            }
            Log("chunkprobe: chunk draw %s count %u start %u base %d stride %u vbOffset %u ibFormat %d ibOffset %u", key, count, start,
                base, stride, vbOffset, ibFormat, ibOffset);
            {
                D3D11_BUFFER_DESC vd{}, id{};
                vb->GetDesc(&vd), ib->GetDesc(&id);
                Log("chunkprobe: vb %p %u B usage %d bind %x cpu %x misc %x | ib %p %u B usage %d", (void*)vb, vd.ByteWidth, vd.Usage, vd.BindFlags,
                    vd.CPUAccessFlags, vd.MiscFlags, (void*)ib, id.ByteWidth, id.Usage);
            }
            std::string idx;
            const UINT isz = ibFormat == DXGI_FORMAT_R32_UINT ? 4 : 2;
            if (ReadBuffer(ib, ibOffset + start * isz, 6 * isz, idx))
            {
                std::string s;
                for (int i = 0; i < 6; ++i)
                {
                    uint32_t v = 0;
                    memcpy(&v, idx.data() + i * isz, isz);
                    s += std::to_string(v) + " ";
                }
                Log("chunkprobe: first indices %s", s.c_str());
            }
            std::string bytes;
            if (ReadBuffer(vb, vbOffset + (UINT)std::max(base, 0) * stride, stride * 4, bytes))
                for (UINT v = 0; v * stride < bytes.size(); ++v)
                {
                    std::string hex, fl;
                    char t[24];
                    for (UINT k = 0; k < stride && v * stride + k < bytes.size(); ++k)
                        snprintf(t, sizeof t, "%02X", (unsigned char)bytes[v * stride + k]), hex += t, hex += (k % 4 == 3) ? " " : "";
                    for (UINT k = 0; k + 4 <= stride; k += 4)
                    {
                        float f;
                        memcpy(&f, bytes.data() + v * stride + k, 4);
                        snprintf(t, sizeof t, "%.4g ", f), fl += t;
                    }
                    Log("chunkprobe: vertex %u: %s| %s", v, hex.c_str(), fl.c_str());
                }
            LogConstant("RenderChunkConstants", "CHUNK_ORIGIN_AND_SCALE", 4);
            LogConstant("PerFrameConstants", "VIEW_POS", 3);
            {
                const World::Vec3 e = World::CameraPos(), v = World::ViewPos();
                Log("chunkprobe: eye %.3f %.3f %.3f camera %.3f %.3f %.3f", e.x, e.y, e.z, v.x, v.y, v.z);
            }
            LogConstant("WorldConstants", "WORLD", 16);
            LogConstant("WorldConstants", "WORLDVIEW", 16);
            LogConstant("WorldConstants", "PROJ", 16);
            LogConstant("WorldConstants", "WORLDVIEWPROJ", 16);
            LogConstant("PerFrameConstants", "VIEW_POS", 3);
        }
        SafeRelease(vs), SafeRelease(ps), SafeRelease(layout), SafeRelease(vb), SafeRelease(ib), SafeRelease(blendState);
        for (ID3D11Buffer*& b : cbs) SafeRelease(b);
    }

    void STDMETHODCALLTYPE hkDrawIndexed(ID3D11DeviceContext* c, UINT count, UINT start, INT base)
    {
        if (ChunkCapture::g_countDrawIndexed) ChunkCapture::g_countDrawIndexed(c, count);
        if (c == s_context && s_entityPass == ChunkCapture::kEntityShadowOnly)
        {
            // Shadow-only: recorded as an entity part, never drawn (nor into the entity depth).
            ID3D11Buffer* cb = nullptr;
            c->VSGetConstantBuffers(0, 1, &cb);
            if (s_entityList.load(std::memory_order_relaxed)) // dev: what the shadow-only pass draws
            {
                ID3D11Buffer* vb = nullptr;
                UINT stride = 0, off = 0;
                c->IAGetVertexBuffers(0, 1, &vb, &stride, &off);
                D3D11_PRIMITIVE_TOPOLOGY topo{};
                c->IAGetPrimitiveTopology(&topo);
                ID3D11BlendState* bs = nullptr;
                FLOAT f[4];
                UINT m;
                c->OMGetBlendState(&bs, f, &m);
                D3D11_BLEND_DESC bd{};
                if (bs) bs->GetDesc(&bd), bs->Release();
                Log("entlist: shadow-only draw count %u cb0 %u stride %u topo %d depthWrite %d blend %d", count, BufferSize(cb), stride, topo,
                    OtherWritesDepth(c), bd.RenderTarget[0].BlendEnable);
                SafeRelease(vb);
            }
            if (cb && s_wantedThisFrame && Room() && s_inWorld.load(std::memory_order_relaxed) && OtherWritesDepth(c)) RecordEntity(c, count, start, base, cb);
            SafeRelease(cb);
            return;
        }
        if (c == s_context && s_inWorld.load(std::memory_order_relaxed))
        {
            if (s_wantedThisFrame && Room()) RecordDraw(c, count, start, base);
            if (s_probe.load(std::memory_order_relaxed) == 2) ProbeDraw(c, count, start, base);
        }
        oDrawIndexed(c, count, start, base);
    }
}

namespace ChunkCapture
{
    void Install(ID3D11Device* device, ID3D11DeviceContext* context)
    {
        if (s_target) return;
        s_device = device, s_context = context;
        void* target = (*reinterpret_cast<void***>(context))[12];
        if (MH_CreateHook(target, reinterpret_cast<void*>(&hkDrawIndexed), reinterpret_cast<void**>(&oDrawIndexed)) == MH_OK &&
            MH_EnableHook(target) == MH_OK)
        {
            s_target = target;
            Log("chunkcapture: hooked DrawIndexed");
        }
        else Log("chunkcapture: DrawIndexed hook failed");
    }

    void Release()
    {
        if (s_target) MH_RemoveHook(s_target), s_target = nullptr;
        if (g_playerShadow) g_playerShadow(false);
        ClearDraws();
        ReleaseCbPool();
        ClearKept();
        EndRun();
        SafeRelease(s_preDepthSrv), SafeRelease(s_preDepth);
        SafeRelease(s_entityDsv), SafeRelease(s_entityDepthSrv), SafeRelease(s_entityDepth);
        SafeRelease(s_preColorSrv), SafeRelease(s_preColor), SafeRelease(s_preColorMs);
        s_context = nullptr, s_device = nullptr;
    }

    void BeginFrame()
    {
        ++s_frame;
        if (!s_kept.empty() && s_frame - s_keptUsed > 120) ClearKept(); // nobody uses them any more
        ClearDraws();
        s_handPass = false;
        s_worldProjFrame = false;
        s_preDepthValid = s_preColorValid = false;
        s_entityDepthValid = false; // cleared on the frame's first entity draw...
        if (s_entityDsv && s_context && s_wanted) s_context->ClearDepthStencilView(s_entityDsv, D3D11_CLEAR_DEPTH, 1.f, 0), s_entityDepthValid = true; // ...or now
        s_wantedThisFrame = s_wanted;
        s_wanted = false; // the consumer says so again every frame
        if (g_playerShadow) g_playerShadow(s_wantPlayerShadow && s_wantedThisFrame);
        s_wantPlayerShadow = false;
        s_wantForward = s_wantForwardNext && s_wantedThisFrame;
        s_wantForwardNext = false;
        s_entityPass = kEntityBoth;
        s_inWorld = true;
        if (s_probe == 1) s_probe = 2, s_groups.clear(), s_dumped = 0, s_seqIds.clear(), s_seq.clear();
    }

    void EndWorld()
    {
        s_inWorld = false;
        if (s_entityList.exchange(false))
            for (size_t i = 0; i < s_entities.size(); ++i)
            {
                const EntityDraw& d = s_entities[i];
                UINT w = 0, h = 0;
                ID3D11Resource* r = nullptr;
                d.tex->GetResource(&r);
                ID3D11Texture2D* t = nullptr;
                if (r && SUCCEEDED(r->QueryInterface(&t))) { D3D11_TEXTURE2D_DESC td; t->GetDesc(&td); w = td.Width, h = td.Height; t->Release(); }
                SafeRelease(r);
                Log("entlist: %zu pass %d count %u tex %p %ux%u ps %p pos %.2f %.2f %.2f light %.2f proj %.4f %.4f %.5f %.5f", i, d.pass, d.count, (void*)d.tex, w, h,
                    (void*)d.ps, d.worldView[12], d.worldView[13], d.worldView[14], d.light[0], d.proj[0], d.proj[5], d.proj[10], d.proj[14]);
            }
        if (s_probe != 2) return;
        s_probe = 0;
        std::vector<std::string> names(s_seqIds.size());
        for (const auto& [k, id] : s_seqIds) names[id] = k;
        for (size_t i = 0; i < names.size(); ++i) Log("chunkprobe: state %zu = %s", i, names[i].c_str());
        std::string seq;
        for (auto [id, n] : s_seq) seq += std::to_string(id) + "x" + std::to_string(n) + " ";
        Log("chunkprobe: order %s", seq.c_str());
        for (const auto& [key, g] : s_groups)
            Log("chunkprobe: %s: %d draws, stride %u, ib %u, topo %u, blend %d, max count %u, VS cbs %s", key.c_str(), g.draws, g.stride,
                g.ibFormat, g.topology, g.blend, g.maxCount, g.cbs.c_str());
    }

    void Probe() { s_probe = 1; }
    void ProbeSequence(ID3D11DeviceContext* c, const char* call, UINT count)
    {
        if (c == s_context && s_entityPass == kEntityShadowOnly && s_entityList.load(std::memory_order_relaxed))
        {
            UINT stride = 0, off = 0;
            ID3D11Buffer* vb = nullptr;
            c->IAGetVertexBuffers(0, 1, &vb, &stride, &off);
            Log("entlist: shadow-only %s count %u stride %u", call, count, stride);
            SafeRelease(vb);
        }
        if (c == s_context && s_inWorld.load(std::memory_order_relaxed) && s_probe.load(std::memory_order_relaxed) == 2)
        {
            UINT stride = 0, off = 0;
            ID3D11Buffer* vb = nullptr;
            c->IAGetVertexBuffers(0, 1, &vb, &stride, &off);
            if (vb) vb->Release();
            SequenceAdd(c, call, count, stride);
        }
    }
    void SetWanted(bool wanted) { s_wanted |= wanted; }
    uint64_t Frame() { return s_frame; }
    void SetLayer(int layer)
    {
        EndRun();
        s_layer = layer, s_layersKnown = true;
    }
    const std::vector<EntityDraw>& EntityDraws() { return s_entities; }
    const std::vector<ForwardDraw>& ForwardDraws() { return s_forward; }
    void SetWantForward(bool wanted) { s_wantForwardNext |= wanted; }
    void HandPass() { s_handPass = true; }
    void LogEntities() { s_entityList = true; }
    void SetEntityPass(int pass) { s_entityPass = pass; }
    void SetWantPlayerShadow(bool wanted) { s_wantPlayerShadow |= wanted; }
    void (*g_playerShadow)(bool wanted) = nullptr;
    const std::vector<Draw>& Draws() { return s_draws; }
    ID3D11ShaderResourceView* PreTranslucentDepth() { return s_preDepthValid ? s_preDepthSrv : nullptr; }
    ID3D11ShaderResourceView* EntityDepth() { return s_entityDepthSrv; }
    bool OwnsDepthView(ID3D11DepthStencilView* dsv) { return dsv && dsv == s_entityDsv; } // cleared every recorded frame (1 = nothing)
    ID3D11ShaderResourceView* PreTranslucentColor() { return s_preColorValid ? s_preColorSrv : nullptr; }
    const std::vector<Draw>& Nearby(float radius)
    {
        s_keptUsed = s_frame;
        // No chunk on screen (straight up into the sky): the camera is read with the first one, but it moves on.
        if (s_draws.empty() && (s_cameraValid = ViewPos(s_camera)))
            for (int i = 0; i < 3; ++i) s_camera[i] -= s_toCamera[i];
        if (!s_cameraValid) return s_draws;
        const double limit = radius + 48.0, used = radius + 16.0; // chunks at the edge shouldn't come and go
        MergeKept(limit);
        s_nearby.clear();
        for (auto it = s_kept.begin(); it != s_kept.end();)
        {
            Kept& k = it->second;
            const double d2 = Distance2(k.world);
            if (d2 > limit * limit || (k.lastSeen != s_frame && s_frame % 16 == k.turn && Gone(k)))
            {
                for (Draw& d : k.draws) ReleaseDraw(d);
                it = s_kept.erase(it);
                continue;
            }
            ++it;
            if (d2 > used * used) continue;
            for (Draw d : k.draws)
            {
                for (int i = 0; i < 3; ++i) d.origin[i] = (float)(k.world[i] - s_camera[i]);
                s_nearby.push_back(d);
            }
        }
        return s_nearby;
    }
}
