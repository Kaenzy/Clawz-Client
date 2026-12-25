#include "chunkmesh.h"
#include "chunkcapture.h"
#include <d3dcompiler.h>
#include <unordered_map>
#include <string>

void Log(const char* fmt, ...);

namespace
{
    const char* kCs = R"(
ByteAddressBuffer vb : register(t0);
RWByteAddressBuffer extras : register(u0);
cbuffer C : register(b0) { uint quads; uint3 pad; };

float3 Pos(uint v) { uint2 h = vb.Load2(v * 20); return float3(f16tof32(h.x), f16tof32(h.x >> 16), f16tof32(h.y)); }
float2 Uv(uint v) { uint u = vb.Load(v * 20 + 16); return float2(u & 0xFFFF, u >> 16) / 65535.0; }
uint PackSnorm(float4 v) { int4 i = int4(round(clamp(v, -1, 1) * 127)); return (i.x & 255) | ((i.y & 255) << 8) | ((i.z & 255) << 16) | ((i.w & 255) << 24); }

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= quads) return;
    uint v0 = id.x * 4;
    float3 p0 = Pos(v0), p1 = Pos(v0 + 1), p2 = Pos(v0 + 2), p3 = Pos(v0 + 3);
    float2 t0 = Uv(v0), t1 = Uv(v0 + 1), t2 = Uv(v0 + 2), t3 = Uv(v0 + 3);
    // Quad triangles are (1,2,0) and (0,2,3); the normal faces the side the game draws (TODO-VERIFY sign in game).
    float3 n = cross(p2 - p1, p0 - p1);
    if (dot(n, n) < 1e-12) n = cross(p3 - p2, p0 - p2);
    n = dot(n, n) > 1e-12 ? normalize(n) : float3(0, 1, 0);
    float3 dp1 = p1 - p0, dp2 = p2 - p0;
    float2 du1 = t1 - t0, du2 = t2 - t0;
    float r = du1.x * du2.y - du2.x * du1.y;
    float3 T = abs(r) > 1e-12 ? (dp1 * du2.y - dp2 * du1.y) / r : float3(1, 0, 0);
    float3 B = abs(r) > 1e-12 ? (dp2 * du1.x - dp1 * du2.x) / r : float3(0, 0, 1);
    T = T - n * dot(n, T);
    T = dot(T, T) > 1e-12 ? normalize(T) : (abs(n.y) < 0.99 ? normalize(cross(float3(0, 1, 0), n)) : float3(1, 0, 0));
    float w = dot(cross(n, T), B) < 0 ? -1 : 1;
    float2 mid = (t0 + t1 + t2 + t3) * 0.25;
    uint3 o = uint3(PackSnorm(float4(n, 0)), PackSnorm(float4(T, w)), uint(round(mid.x * 65535)) | (uint(round(mid.y * 65535)) << 16));
    [unroll] for (uint k = 0; k < 4; ++k) extras.Store3((v0 + k) * 12, o);
}
)";

    // Same packed mid-UV as the pack and vsFar. Widen by a texel to include
    // point-sampler rounding at cell edges. False positives only cost a replay.
    const char* kMaterials = R"(
ByteAddressBuffer extras : register(t0);
Texture2D<float> water : register(t1);
Texture2D<float> ids : register(t2);
RWBuffer<uint> flags : register(u0);
cbuffer C : register(b0) { uint quads, slot; uint2 pad; };
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= quads) return;
    uint packed = extras.Load(id.x * 48 + 8);
    float2 uv = float2(packed & 65535, packed >> 16) / 65535.0;
    uint2 size;
    water.GetDimensions(size.x, size.y);
    int2 cell = int2(uv * size);
    uint bits = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
            if (water.Load(int3(cell + int2(x,y), 0)) > 0.5) bits |= 1;
    // The terrain VS samples the four points at mid +/- half a cell.
    // Certify water only if a marked cell lies strictly inside that footprint,
    // well clear of point-sampler rounding (including packed UNORM conversion).
    float2 texel = uv * size;
    int2 lo = int2(floor(texel - 0.5));
    bool marked = false;
    [unroll] for (int dy = 0; dy <= 1; ++dy)
        [unroll] for (int dx = 0; dx <= 1; ++dx)
        {
            int2 q = lo + int2(dx, dy);
            if (water.Load(int3(q, 0)) > 0.5) marked = true;
        }
    if (!marked || any(abs(frac(texel) - 0.5) < 0.02)) bits |= 4; // a single uncertain quad vetoes the optimization
    ids.GetDimensions(size.x, size.y);
    cell = int2(uv * size);
    [unroll] for (int j = -1; j <= 1; ++j)
        [unroll] for (int i = -1; i <= 1; ++i)
            if (ids.Load(int3(cell + int2(i,j), 0)) < -0.5) bits |= 2;
    if (bits) InterlockedOr(flags[slot], bits);
}
)";

    struct Range { UINT offset, start, count; INT base; bool operator==(const Range&) const = default; };
    struct Entry
    {
        ID3D11Buffer* extras = nullptr;
        uint64_t lastFrame = 0;
        ID3D11ShaderResourceView* srv = nullptr;
        uint64_t atlas = 0, generation = 0;
        UINT flags = ChunkMesh::Unknown;
        std::vector<Range> waterRanges;
    };
    std::unordered_map<ID3D11Buffer*, Entry> s_cache; // key holds a reference (pointer can't be reused while cached)
    ID3D11ComputeShader* s_cs = nullptr;
    ID3D11Buffer* s_cb = nullptr;
    ID3D11Buffer* s_scratch = nullptr; // raw copy of the vertex buffer being processed
    ID3D11ShaderResourceView* s_scratchSrv = nullptr;
    UINT s_scratchSize = 0;
    uint64_t s_frame = 0;
    bool s_failed = false;

    template <class T> void SafeRelease(T*& p) { if (p) p->Release(), p = nullptr; }

    struct MaterialBatch
    {
        static constexpr UINT capacity = 256;
        ID3D11ComputeShader* cs = nullptr;
        ID3D11Buffer *output = nullptr, *readback = nullptr;
        ID3D11UnorderedAccessView* uav = nullptr;
        std::vector<ID3D11Buffer*> pending;
        uint64_t generation = 1, changed = 0, submitted = 0;
        bool failed = false;

        bool Init(ID3D11Device* dev)
        {
            if (failed || cs) return !failed;
            failed = true;
            ID3DBlob* b = nullptr;
            if (FAILED(D3DCompile(kMaterials, strlen(kMaterials), "materials", nullptr, nullptr, "main", "cs_5_0",
                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, nullptr))) return false;
            HRESULT hr = dev->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &cs);
            b->Release();
            D3D11_BUFFER_DESC d{capacity * sizeof(UINT), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS};
            D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_R32_UINT, view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            view.Buffer.NumElements = capacity;
            if (FAILED(hr) || FAILED(dev->CreateBuffer(&d, nullptr, &output)) ||
                FAILED(dev->CreateUnorderedAccessView(output, &view, &uav))) return false;
            d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(dev->CreateBuffer(&d, nullptr, &readback))) return false;
            failed = false;
            return true;
        }

        void Collect(ID3D11DeviceContext* ctx)
        {
            if (pending.empty()) return;
            D3D11_MAPPED_SUBRESOURCE m;
            if (FAILED(ctx->Map(readback, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) return;
            for (size_t i = 0; i < pending.size(); ++i)
            {
                auto it = s_cache.find(pending[i]);
                if (it != s_cache.end() && it->second.generation == submitted)
                {
                    const UINT bits = static_cast<const UINT*>(m.pData)[i];
                    it->second.flags = bits == ChunkMesh::Water ? ChunkMesh::Water | ChunkMesh::OnlyWater : bits & ChunkMesh::Unknown;
                }
            }
            ctx->Unmap(readback, 0);
            pending.clear();
        }
        void Release()
        {
            SafeRelease(cs), SafeRelease(output), SafeRelease(readback), SafeRelease(uav);
            pending.clear(), failed = false, ++generation;
        }
    } s_batch;

    bool Init(ID3D11Device* dev)
    {
        if (s_cs) return true;
        if (s_failed) return false;
        ID3DBlob *b = nullptr, *err = nullptr;
        if (FAILED(D3DCompile(kCs, strlen(kCs), "chunkmesh", nullptr, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err)))
        {
            Log("chunkmesh: compile failed: %s", err ? (const char*)err->GetBufferPointer() : "?");
            if (err) err->Release();
            s_failed = true;
            return false;
        }
        const bool ok = SUCCEEDED(dev->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_cs));
        b->Release();
        D3D11_BUFFER_DESC cd{16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        if (!ok || FAILED(dev->CreateBuffer(&cd, nullptr, &s_cb))) { SafeRelease(s_cs); s_failed = true; return false; }
        return true;
    }

    bool EnsureScratch(ID3D11Device* dev, UINT size)
    {
        if (s_scratch && s_scratchSize >= size) return true;
        SafeRelease(s_scratchSrv), SafeRelease(s_scratch);
        size = (size + 0xFFFF) & ~0xFFFFu;
        D3D11_BUFFER_DESC d{size, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
        if (FAILED(dev->CreateBuffer(&d, nullptr, &s_scratch))) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R32_TYPELESS, sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        sv.BufferEx.NumElements = size / 4, sv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        if (FAILED(dev->CreateShaderResourceView(s_scratch, &sv, &s_scratchSrv))) return SafeRelease(s_scratch), false;
        s_scratchSize = size;
        return true;
    }

    ID3D11Buffer* Build(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* vb)
    {
        D3D11_BUFFER_DESC vd;
        vb->GetDesc(&vd);
        const UINT quads = vd.ByteWidth / 80;
        if (!quads || !EnsureScratch(dev, vd.ByteWidth)) return nullptr;
        D3D11_BUFFER_DESC ed{quads * 4 * ChunkMesh::kStride, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0,
                             D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
        ID3D11Buffer* extras = nullptr;
        ID3D11UnorderedAccessView* uav = nullptr;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_TYPELESS, ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = ed.ByteWidth / 4, ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(dev->CreateBuffer(&ed, nullptr, &extras)) || FAILED(dev->CreateUnorderedAccessView(extras, &ud, &uav)))
        {
            SafeRelease(extras);
            return nullptr;
        }
        D3D11_BOX box{0, 0, 0, vd.ByteWidth, 1, 1};
        ctx->CopySubresourceRegion(s_scratch, 0, 0, 0, 0, vb, 0, &box);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ctx->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            const UINT c[4] = {quads, 0, 0, 0};
            memcpy(m.pData, c, 16);
            ctx->Unmap(s_cb, 0);
        }
        else { uav->Release(); extras->Release(); return nullptr; }
        ctx->CSSetShader(s_cs, nullptr, 0);
        ctx->CSSetShaderResources(0, 1, &s_scratchSrv);
        ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        ctx->CSSetConstantBuffers(0, 1, &s_cb);
        ctx->Dispatch((quads + 63) / 64, 1, 1);
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ID3D11UnorderedAccessView* nullUav = nullptr;
        ctx->CSSetShaderResources(0, 1, &nullSrv);
        ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
        ctx->CSSetShader(nullptr, nullptr, 0);
        uav->Release();
        return extras;
    }
}

namespace ChunkMesh
{
    ID3D11Buffer* Extras(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* vb)
    {
        if (!vb) return nullptr;
        auto it = s_cache.find(vb);
        if (it != s_cache.end())
        {
            it->second.lastFrame = s_frame;
            return it->second.extras;
        }
        if (!Init(dev)) return nullptr;
        ID3D11Buffer* extras = Build(dev, ctx, vb);
        if (!extras) return nullptr;
        vb->AddRef();
        s_cache.emplace(vb, Entry{extras, s_frame});
        return extras;
    }

    bool Holds(ID3D11Buffer* vb) { return s_cache.count(vb) != 0; }

    bool NewWaterRange(const ChunkCapture::Draw& d, UINT64 atlas)
    {
        auto& e = s_cache.at(d.vb);
        if (e.atlas != atlas) e.waterRanges.clear(), e.atlas = atlas;
        Range range{d.vbOffset, d.start, d.count, d.base};
        for (const auto& seen : e.waterRanges) if (seen == range) return false;
        e.waterRanges.push_back(range);
        return true;
    }

    void InvalidateMaterials() { ++s_batch.generation; s_batch.changed = s_frame; }

    void Materials(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* mask,
                   ID3D11ShaderResourceView* ids, const std::vector<ChunkCapture::Draw>& draws, std::vector<UINT>& result)
    {
        auto& b = s_batch;
        result.assign(draws.size(), Unknown);
        b.Collect(ctx);
        // Avoid rescanning while new water tiles stream in. Unknown meshes keep both passes.
        if (!mask || s_frame - b.changed < 2 || !b.Init(dev)) return;
        const bool available = b.pending.empty();
        for (size_t i = 0; i < draws.size(); ++i)
        {
            const auto& d = draws[i];
            if (d.translucent || d.portal) continue;
            auto it = s_cache.find(d.vb);
            if (it == s_cache.end()) continue;
            Entry& e = it->second;
            if (e.generation == b.generation) { result[i] = e.flags; continue; }
            if (!available || b.pending.size() >= b.capacity) continue;
            D3D11_BUFFER_DESC desc;
            e.extras->GetDesc(&desc);
            if (!e.srv)
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC view{};
                view.Format = DXGI_FORMAT_R32_TYPELESS, view.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
                view.BufferEx.NumElements = desc.ByteWidth / 4, view.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
                if (FAILED(dev->CreateShaderResourceView(e.extras, &view, &e.srv))) continue;
            }
            D3D11_MAPPED_SUBRESOURCE m;
            if (FAILED(ctx->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) continue;
            const UINT c[4] = {desc.ByteWidth / (4 * kStride), (UINT)b.pending.size(), 0, 0};
            memcpy(m.pData, c, sizeof c);
            ctx->Unmap(s_cb, 0);
            if (b.pending.empty())
            {
                const UINT zero[4] = {};
                ctx->ClearUnorderedAccessViewUint(b.uav, zero);
                ctx->CSSetShader(b.cs, nullptr, 0);
                ctx->CSSetUnorderedAccessViews(0, 1, &b.uav, nullptr);
                ctx->CSSetConstantBuffers(0, 1, &s_cb);
                ID3D11ShaderResourceView* textures[] = {mask, ids};
                ctx->CSSetShaderResources(1, 2, textures);
            }
            ctx->CSSetShaderResources(0, 1, &e.srv);
            ctx->Dispatch((c[0] + 63) / 64, 1, 1);
            e.generation = b.generation, e.flags = Unknown;
            b.pending.push_back(d.vb);
        }
        if (available && !b.pending.empty())
        {
            ID3D11ShaderResourceView* none[3] = {};
            ID3D11UnorderedAccessView* nullUav = nullptr;
            ctx->CSSetShaderResources(0, 3, none);
            ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
            ctx->CSSetShader(nullptr, nullptr, 0);
            ctx->CopyResource(b.readback, b.output);
            b.submitted = b.generation;
        }
    }

    void EndFrame()
    {
        ++s_frame;
        if (s_frame % 60) return;
        for (auto it = s_cache.begin(); it != s_cache.end();)
            if (s_frame - it->second.lastFrame > 600)
            {
                SafeRelease(it->second.srv);
                it->second.extras->Release();
                it->first->Release();
                it = s_cache.erase(it);
            }
            else ++it;
    }

    void Release()
    {
        s_batch.Release();
        for (auto& [vb, e] : s_cache) SafeRelease(e.srv), e.extras->Release(), vb->Release();
        s_cache.clear();
        SafeRelease(s_cs), SafeRelease(s_cb), SafeRelease(s_scratchSrv), SafeRelease(s_scratch);
        s_scratchSize = 0;
        s_failed = false;
    }
}
