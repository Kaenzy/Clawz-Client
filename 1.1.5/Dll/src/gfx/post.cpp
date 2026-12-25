// Post-processing (post.h): depth fog, dynamic light and "shaders lite" (sharpen, bloom, grading,
// vignette, grain).
#include "post.h"
#include "world.h"
#include "menu.h"
#include <d3dcompiler.h>
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
    template <class T>
    void SafeRelease(T*& p)
    {
        if (p) p->Release();
        p = nullptr;
    }

    const char* kShader = R"(
        cbuffer P : register(b0)
        {
            float4 p0; // 1/w, 1/h, time, unused
            float4 p1; // depth a, depth b, x scale, y scale
            float4 p2; // fog distance, fog power, fog opacity, sky fog
            float4 p3; // fog rgb, camera pitch (radians, + = down)
            float4 p4; // fog on, has world copy (A), has hand copy (B), blur step
            float4 p5; // exposure, contrast, saturation, temperature
            float4 p6; // tint, lift, bloom, bloom threshold
            float4 p7; // shadows rgb, vignette
            float4 p8; // highlights rgb, grain
            float4 p9; // sharpen, grade on, blur dir x, blur dir y
            float4 p10; // light rgb, light strength (0 = off)
            float4 p11; // light radius, flicker, depth on, unused
        };
        Texture2D frame : register(t0);
    #ifdef MS
        Texture2DMS<float> depthA : register(t1);
        Texture2DMS<float> depthB : register(t2);
        float LoadA(int2 p) { return depthA.Load(p, 0); }
        float LoadB(int2 p) { return depthB.Load(p, 0); }
    #else
        Texture2D<float> depthA : register(t1);
        Texture2D<float> depthB : register(t2);
        float LoadA(int2 p) { return depthA.Load(int3(p, 0)); }
        float LoadB(int2 p) { return depthB.Load(int3(p, 0)); }
    #endif
        Texture2D bloomTex : register(t3);
        SamplerState linearClamp : register(s0);

        struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
        V vs(uint id : SV_VertexID)
        {
            V o;
            o.uv = float2((id << 1) & 2, id & 2);
            o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
            return o;
        }

        static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);

        // World depth at a pixel (without the hand); the hand / held item gives -1.
        float WorldDepth(int2 px)
        {
            if (p4.y > 0.5 && p4.z > 0.5 && LoadB(px) < 1.0) return -1;
            return p4.y > 0.5 ? LoadA(px) : LoadB(px);
        }

        // View-space ray through a pixel center (z = 1; x right, y up).
        float3 ViewDir(float2 px)
        {
            float2 uv = px * p0.xy;
            return float3((uv.x * 2 - 1) / p1.z, (1 - uv.y * 2) / p1.w, 1);
        }

        // 0 = clear .. 1 = fully fogged, at a full-resolution pixel.
        float FogAmount(int2 px, float2 uv)
        {
            if (p4.x < 0.5) return 0;
            float d = WorldDepth(px);
            if (d < 0) return 0; // the hand / held item
            float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
            float3 dir = float3(ndc.x / p1.z, ndc.y / p1.w, 1);
            if (d >= 0.99999)
            {
                // Sky: fogged from the horizon up; the denser the fog, the higher it reaches.
                float3 n = normalize(dir);
                float up = n.y * cos(p3.w) - n.z * sin(p3.w);
                float spread = clamp(64.0 / p2.x, 0.12, 4.0);
                float s = 1 - saturate(max(up, 0) / spread);
                return p2.z * p2.w * s * s * (3 - 2 * s);
            }
            float z = p1.y / (d - p1.x);
            float t = max(z * length(dir), 0) / p2.x;
            return p2.z * (1 - exp(-3.0 * pow(t, p2.y)));
        }

        float3 Grade(float3 c)
        {
            c *= p5.x;
            c *= float3(1 + p5.w * 0.08, 1 + p6.x * 0.05, 1 - p5.w * 0.08);
            c = p6.y + c * (1 - p6.y);
            float l = dot(saturate(c), kLuma);
            c += p7.rgb * (1 - l) * (1 - l) + p8.rgb * l * l;
            c = (c - 0.5) * p5.y + 0.5;
            l = dot(c, kLuma);
            return lerp(l.xxx, c, p5.z);
        }

        float3 ViewPos(int2 px, float d) { return ViewDir(px + 0.5) * (p1.y / (d - p1.x)); }

        // Held light: falls off like block light (linear over the radius, softened), shaded by the
        // surface normal from neighbouring depths; brightens dark pixels much more than lit ones.
        float3 DynamicLight(float3 c, int2 px)
        {
            float d = WorldDepth(px);
            if (d < 0) return c * (1 + p10.w * 0.35 * (1 - dot(saturate(c), kLuma))); // the hand holding it
            if (d >= 0.99999) return c;
            float3 pos = ViewPos(px, d);
            // Normal from the closer neighbour on each axis (no halos across depth edges).
            float dl = WorldDepth(px - int2(1, 0)), dr = WorldDepth(px + int2(1, 0));
            float du = WorldDepth(px - int2(0, 1)), dd = WorldDepth(px + int2(0, 1));
            float3 px0 = abs(dl - d) < abs(dr - d) && dl > 0 ? pos - ViewPos(px - int2(1, 0), dl) : ViewPos(px + int2(1, 0), max(dr, 0.0001)) - pos;
            float3 py0 = abs(du - d) < abs(dd - d) && du > 0 ? pos - ViewPos(px - int2(0, 1), du) : ViewPos(px + int2(0, 1), max(dd, 0.0001)) - pos;
            float3 n = normalize(cross(px0, py0)); // facing the camera = -z
            float3 lightPos = float3(0.3, -0.25, 0.3); // just right of and below the eye, like the held item
            float3 toLight = lightPos - pos;
            float dist = length(toLight);
            float f = saturate(1 - dist / p11.x);
            f = f * f * (3 - 2 * f);
            if (p11.y > 0)
            {
                float t = p0.z;
                // Slow, uneven candle waver (three incommensurate waves, ~0.3-1 Hz).
                float w = sin(t * 2.1) * 0.5 + sin(t * 3.7 + 1.3) * 0.3 + sin(t * 6.1 + 4.0) * 0.2;
                f *= 1 - p11.y * 0.09 * (1 + w);
            }
            float ndl = saturate(dot(n, toLight / max(dist, 0.001)));
            float lit = f * p10.w * (0.3 + 0.7 * ndl);
            float dark = 1 - dot(saturate(c), kLuma);
            return c * (1 + lit * p10.rgb * 4.0 * dark * dark) + p10.rgb * lit * 0.025;
        }

        // Bloom bright pass (quarter resolution): what glows, after fog.
        float4 psBright(V i) : SV_Target
        {
            float2 t = p0.xy;
            float3 c = (frame.Sample(linearClamp, i.uv + t * float2(-1, -1)).rgb + frame.Sample(linearClamp, i.uv + t * float2(1, -1)).rgb +
                        frame.Sample(linearClamp, i.uv + t * float2(-1, 1)).rgb + frame.Sample(linearClamp, i.uv + t * float2(1, 1)).rgb) * 0.25;
            int2 px = int2(i.uv / p0.xy);
            if (p10.w > 0) c = DynamicLight(c, px);
            c = lerp(c, p3.rgb, FogAmount(px, i.uv));
            float l = dot(c, kLuma);
            return float4(c * smoothstep(p6.w, p6.w + 0.25, l), 1);
        }

        // 9-tap gaussian along p9.zw (bloom texels, spaced p4.w apart).
        float4 psBlur(V i) : SV_Target
        {
            static const float w[5] = {0.2270, 0.1945, 0.1216, 0.0540, 0.0162};
            float2 step = p9.zw * p4.w;
            float3 c = bloomTex.Sample(linearClamp, i.uv).rgb * w[0];
            [unroll] for (int k = 1; k < 5; ++k)
                c += (bloomTex.Sample(linearClamp, i.uv + step * k).rgb + bloomTex.Sample(linearClamp, i.uv - step * k).rgb) * w[k];
            return float4(c, 1);
        }

        float Hash(float2 p) { return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453); }

        float4 psFinal(V i) : SV_Target
        {
            int2 px = int2(i.pos.xy);
            float3 c = frame.Load(int3(px, 0)).rgb;
            if (p9.x > 0)
            {
                float3 n = frame.Load(int3(px + int2(0, -1), 0)).rgb + frame.Load(int3(px + int2(0, 1), 0)).rgb +
                           frame.Load(int3(px + int2(-1, 0), 0)).rgb + frame.Load(int3(px + int2(1, 0), 0)).rgb;
                c = saturate(c + (c - n * 0.25) * p9.x * 1.6);
            }
            if (p10.w > 0) c = DynamicLight(c, px);
            c = lerp(c, p3.rgb, FogAmount(px, i.uv));
            if (p6.z > 0) c += bloomTex.Sample(linearClamp, i.uv).rgb * p6.z;
            if (p9.y > 0.5)
            {
                c = Grade(c);
                float2 v = (i.uv - 0.5) * float2(p0.y / p0.x, 1);
                c *= 1 - p7.w * 0.8 * smoothstep(0.25, 0.95, length(v) * 1.15);
                float g = Hash(i.pos.xy + frac(p0.z * 7.31) * 913.7) - 0.5;
                c += g * p8.w * 0.14 * (1 - 0.5 * dot(saturate(c), kLuma));
            }
            return float4(saturate(c), 1);
        }
    )";

    ID3D11VertexShader* s_vs;
    ID3D11PixelShader *s_psBright[2], *s_psFinal[2], *s_psBlur; // [ms]
    ID3D11Buffer* s_cb;
    ID3D11SamplerState* s_linear;
    ID3D11RasterizerState* s_raster;
    ID3D11DepthStencilState* s_noDepth;
    bool s_failed;

    // Frame copy (input) and output, typeless like the back buffer; quarter-res bloom ping-pong.
    ID3D11Texture2D *s_frame, *s_out, *s_bloom[2];
    ID3D11ShaderResourceView *s_frameSrv, *s_bloomSrv[2];
    ID3D11RenderTargetView *s_outRtv, *s_bloomRtv[2];
    UINT s_w, s_h;
    DXGI_FORMAT s_format = DXGI_FORMAT_UNKNOWN;

    // Depth copies: A = world at the mid-frame clear, B = at the UI stage.
    struct DepthCopy
    {
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        bool valid = false, unsupported = false;
        void Release() { SafeRelease(srv), SafeRelease(tex), valid = false; }
        bool Copy(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT w, UINT h)
        {
            if (!dsv) return false;
            ID3D11Resource* res = nullptr;
            dsv->GetResource(&res);
            ID3D11Texture2D* src = nullptr;
            const bool isTex = res && SUCCEEDED(res->QueryInterface(IID_PPV_ARGS(&src)));
            SafeRelease(res);
            if (!isTex) return false;
            D3D11_TEXTURE2D_DESC d;
            src->GetDesc(&d);
            if (d.Width != w || d.Height != h || d.ArraySize != 1) return src->Release(), false;
            if (!tex || d.Format != desc.Format || d.SampleDesc.Count != desc.SampleDesc.Count || d.Width != desc.Width || d.Height != desc.Height)
            {
                Release();
                desc = d;
                DXGI_FORMAT storage, view;
                switch (d.Format)
                {
                case DXGI_FORMAT_D24_UNORM_S8_UINT: case DXGI_FORMAT_R24G8_TYPELESS:
                    storage = DXGI_FORMAT_R24G8_TYPELESS; view = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; break;
                case DXGI_FORMAT_D32_FLOAT: case DXGI_FORMAT_R32_TYPELESS:
                    storage = DXGI_FORMAT_R32_TYPELESS; view = DXGI_FORMAT_R32_FLOAT; break;
                case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: case DXGI_FORMAT_R32G8X24_TYPELESS:
                    storage = DXGI_FORMAT_R32G8X24_TYPELESS; view = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; break;
                case DXGI_FORMAT_D16_UNORM: case DXGI_FORMAT_R16_TYPELESS:
                    storage = DXGI_FORMAT_R16_TYPELESS; view = DXGI_FORMAT_R16_UNORM; break;
                default: unsupported = true; src->Release(); return false;
                }
                D3D11_TEXTURE2D_DESC td = d;
                td.Format = storage, td.Usage = D3D11_USAGE_DEFAULT, td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
                td.CPUAccessFlags = 0, td.MiscFlags = 0, td.MipLevels = 1;
                D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
                sv.Format = view;
                sv.ViewDimension = d.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
                sv.Texture2D.MipLevels = 1;
                if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || FAILED(dev->CreateShaderResourceView(tex, &sv, &srv)))
                {
                    Release();
                    unsupported = true;
                    src->Release();
                    return false;
                }
                Log("post: depth copy %ux%u format %d, %u samples", d.Width, d.Height, d.Format, d.SampleDesc.Count);
            }
            ctx->CopyResource(tex, src);
            src->Release();
            return valid = true;
        }
    } s_depthA, s_depthB;

    // The world's multisampled colour, copied at its resolve: the shader pack rebuilds edge pixels from their
    // geometry samples (the resolved image mixes in the game's own sky, e.g. a bright Skybox picture, which
    // showed as light outlines around everything against the pack's sky).
    struct ColorCopy
    {
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        bool valid = false;
        void Release() { SafeRelease(srv), SafeRelease(tex), valid = false; }
        static DXGI_FORMAT ViewFormat(DXGI_FORMAT f)
        {
            switch (f)
            {
            case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
            case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
            case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
            case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
            default: return f;
            }
        }
        bool Copy(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Resource* res)
        {
            ID3D11Texture2D* src = nullptr;
            if (!res || FAILED(res->QueryInterface(IID_PPV_ARGS(&src)))) return false;
            D3D11_TEXTURE2D_DESC d;
            src->GetDesc(&d);
            if (d.SampleDesc.Count < 2 || d.ArraySize != 1) return src->Release(), valid = false;
            if (!tex || d.Format != desc.Format || d.SampleDesc.Count != desc.SampleDesc.Count || d.Width != desc.Width || d.Height != desc.Height)
            {
                Release();
                desc = d;
                D3D11_TEXTURE2D_DESC td = d;
                td.Usage = D3D11_USAGE_DEFAULT, td.BindFlags = D3D11_BIND_SHADER_RESOURCE, td.CPUAccessFlags = 0, td.MiscFlags = 0, td.MipLevels = 1;
                D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
                sv.Format = ViewFormat(d.Format);
                sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
                if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || FAILED(dev->CreateShaderResourceView(tex, &sv, &srv)))
                {
                    Log("post: world colour copy failed (format %d, %u samples)", d.Format, d.SampleDesc.Count);
                    Release();
                    src->Release();
                    return false;
                }
                Log("post: world colour copy %ux%u format %d, %u samples", d.Width, d.Height, d.Format, d.SampleDesc.Count);
            }
            ctx->CopyResource(tex, src);
            src->Release();
            return valid = true;
        }
    } s_colorMs;

    float s_a = 0.f, s_b = 0.f, s_xs = 1.f, s_ys = 1.f;
    Post::Fog s_fog;
    Post::Grade s_grade;
    Post::Light s_light;
    // The modules set their effect every frame; one that stops doing so is off. Counted in frames, so that a slow frame
    // (chunks loading, a pack reload) isn't shown without its effects.
    uint64_t s_frameNo = 100, s_fogAt = 0, s_gradeAt = 0, s_lightAt = 0;
    bool Recent(uint64_t at) { return s_frameNo - at <= 2; }

    bool FogOn() { return Recent(s_fogAt); }
    bool GradeOn() { return Recent(s_gradeAt); }
    bool LightOn() { return Recent(s_lightAt) && s_light.strength > 0.001f; }

    bool CreatePipeline(ID3D11Device* dev)
    {
        ID3DBlob* err = nullptr;
        auto compile = [&](const char* entry, const char* target, bool ms, ID3DBlob** out) {
            const D3D_SHADER_MACRO defs[] = {{"MS", "1"}, {nullptr, nullptr}};
            const bool ok = SUCCEEDED(D3DCompile(kShader, strlen(kShader), "post", ms ? defs : nullptr, nullptr, entry, target,
                                                 D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err));
            if (!ok) Log("post: shader %s failed: %s", entry, err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            SafeRelease(err);
            return ok;
        };
        ID3DBlob* b = nullptr;
        if (!compile("vs", "vs_4_0", false, &b)) return false;
        dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_vs);
        SafeRelease(b);
        if (!compile("psBlur", "ps_4_1", false, &b)) return false;
        dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_psBlur);
        SafeRelease(b);
        for (int ms = 0; ms < 2; ++ms)
        {
            if (!compile("psBright", "ps_4_1", ms, &b)) return false;
            dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_psBright[ms]);
            SafeRelease(b);
            if (!compile("psFinal", "ps_4_1", ms, &b)) return false;
            dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_psFinal[ms]);
            SafeRelease(b);
        }
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = 12 * 16, cbd.Usage = D3D11_USAGE_DYNAMIC, cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER, cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        dev->CreateBuffer(&cbd, nullptr, &s_cb);
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        dev->CreateSamplerState(&sd, &s_linear);
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID, rd.CullMode = D3D11_CULL_NONE, rd.DepthClipEnable = TRUE;
        dev->CreateRasterizerState(&rd, &s_raster);
        D3D11_DEPTH_STENCIL_DESC dd{};
        dev->CreateDepthStencilState(&dd, &s_noDepth);
        return s_vs && s_psBlur && s_psBright[1] && s_psFinal[1] && s_cb && s_linear && s_raster && s_noDepth;
    }

    void ReleaseTextures()
    {
        SafeRelease(s_frameSrv), SafeRelease(s_outRtv), SafeRelease(s_frame), SafeRelease(s_out);
        for (int i = 0; i < 2; ++i) SafeRelease(s_bloomSrv[i]), SafeRelease(s_bloomRtv[i]), SafeRelease(s_bloom[i]);
        s_w = s_h = 0;
        s_format = DXGI_FORMAT_UNKNOWN;
    }

    bool CreateTextures(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& back)
    {
        ReleaseTextures();
        DXGI_FORMAT storage = back.Format, view = back.Format;
        switch (back.Format)
        {
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            storage = DXGI_FORMAT_B8G8R8A8_TYPELESS; view = DXGI_FORMAT_B8G8R8A8_UNORM; break;
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            storage = DXGI_FORMAT_R8G8B8A8_TYPELESS; view = DXGI_FORMAT_R8G8B8A8_UNORM; break;
        case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            storage = DXGI_FORMAT_R10G10B10A2_TYPELESS; view = DXGI_FORMAT_R10G10B10A2_UNORM; break;
        default: break;
        }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = back.Width, td.Height = back.Height, td.MipLevels = td.ArraySize = 1, td.Format = storage;
        td.SampleDesc.Count = 1, td.Usage = D3D11_USAGE_DEFAULT, td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = view, sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
        D3D11_RENDER_TARGET_VIEW_DESC rv{};
        rv.Format = view, rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_frame)) || FAILED(dev->CreateTexture2D(&td, nullptr, &s_out)) ||
            FAILED(dev->CreateShaderResourceView(s_frame, &sv, &s_frameSrv)) || FAILED(dev->CreateRenderTargetView(s_out, &rv, &s_outRtv)))
            return false;
        D3D11_TEXTURE2D_DESC bd = td;
        bd.Width = std::max(1u, back.Width / 4), bd.Height = std::max(1u, back.Height / 4), bd.Format = DXGI_FORMAT_R11G11B10_FLOAT;
        for (int i = 0; i < 2; ++i)
            if (FAILED(dev->CreateTexture2D(&bd, nullptr, &s_bloom[i])) || FAILED(dev->CreateShaderResourceView(s_bloom[i], nullptr, &s_bloomSrv[i])) ||
                FAILED(dev->CreateRenderTargetView(s_bloom[i], nullptr, &s_bloomRtv[i])))
                return false;
        s_w = back.Width, s_h = back.Height, s_format = back.Format;
        return true;
    }

    // Everything the passes touch, restored afterwards.
    struct StateBackup
    {
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        UINT vpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ID3D11RasterizerState* raster = nullptr;
        ID3D11BlendState* blend = nullptr;
        FLOAT factor[4];
        UINT mask = 0;
        ID3D11DepthStencilState* depth = nullptr;
        UINT ref = 0;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11ShaderResourceView* srv[4] = {};
        ID3D11SamplerState* sampler = nullptr;
        ID3D11Buffer* cb = nullptr;
        ID3D11InputLayout* layout = nullptr;
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        void Save(ID3D11DeviceContext* c)
        {
            c->OMGetRenderTargets(1, &rtv, &dsv);
            c->RSGetViewports(&vpCount, vps);
            c->RSGetState(&raster);
            c->OMGetBlendState(&blend, factor, &mask);
            c->OMGetDepthStencilState(&depth, &ref);
            c->VSGetShader(&vs, nullptr, nullptr);
            c->PSGetShader(&ps, nullptr, nullptr);
            c->PSGetShaderResources(0, 4, srv);
            c->PSGetSamplers(0, 1, &sampler);
            c->PSGetConstantBuffers(0, 1, &cb);
            c->IAGetInputLayout(&layout);
            c->IAGetPrimitiveTopology(&topology);
        }
        void Restore(ID3D11DeviceContext* c)
        {
            c->OMSetRenderTargets(1, &rtv, dsv);
            c->RSSetViewports(vpCount, vps);
            c->RSSetState(raster);
            c->OMSetBlendState(blend, factor, mask);
            c->OMSetDepthStencilState(depth, ref);
            c->VSSetShader(vs, nullptr, 0);
            c->PSSetShader(ps, nullptr, 0);
            c->PSSetShaderResources(0, 4, srv);
            c->PSSetSamplers(0, 1, &sampler);
            c->PSSetConstantBuffers(0, 1, &cb);
            c->IASetInputLayout(layout);
            c->IASetPrimitiveTopology(topology);
            SafeRelease(rtv), SafeRelease(dsv), SafeRelease(raster), SafeRelease(blend), SafeRelease(depth), SafeRelease(vs), SafeRelease(ps);
            for (auto& s : srv) SafeRelease(s);
            SafeRelease(sampler), SafeRelease(cb), SafeRelease(layout);
        }
    };

    void Pass(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, UINT w, UINT h, ID3D11PixelShader* ps, ID3D11ShaderResourceView* const* srvs)
    {
        const D3D11_VIEWPORT vp{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        ctx->OMSetRenderTargets(1, &target, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetShaderResources(0, 4, srvs);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none[4] = {};
        ctx->PSSetShaderResources(0, 4, none);
    }

    void Upload(ID3D11DeviceContext* ctx, const float* data)
    {
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ctx->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            memcpy(m.pData, data, 48 * sizeof(float));
            ctx->Unmap(s_cb, 0);
        }
    }
}

namespace Post
{
    void SetFog(const Fog& f) { s_fog = f, s_fogAt = s_frameNo; }
    void SetGrade(const Grade& g) { s_grade = g, s_gradeAt = s_frameNo; }
    void SetLight(const Light& l) { s_light = l, s_lightAt = s_frameNo; }
    PackRuntime::Frame s_packFrame;
    uint64_t s_packAt = 0;
    void SetPack(const PackRuntime::Frame& f) { s_packFrame = f, s_packAt = s_frameNo; }
    bool PackOn() { return Recent(s_packAt); }

    bool WantsDepth() { return FogOn() || LightOn() || PackOn(); }
    void SetProjection(float a, float b, float xScale, float yScale) { s_a = a, s_b = b, s_xs = xScale, s_ys = yScale; }
    void NewFrame() { ++s_frameNo, s_depthA.valid = s_depthB.valid = s_colorMs.valid = false; }

    void CaptureWorldColor(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Resource* msaaColor)
    {
        if (PackOn()) s_colorMs.Copy(dev, ctx, msaaColor);
    }

    // Size of the texture behind a view (0 when it isn't a 2D texture).
    void ViewSize(ID3D11View* view, UINT& w, UINT& h)
    {
        w = h = 0;
        ID3D11Resource* res = nullptr;
        view->GetResource(&res);
        ID3D11Texture2D* tex = nullptr;
        if (res && SUCCEEDED(res->QueryInterface(IID_PPV_ARGS(&tex))))
        {
            D3D11_TEXTURE2D_DESC d;
            tex->GetDesc(&d);
            w = d.Width, h = d.Height;
            tex->Release();
        }
        SafeRelease(res);
    }

    void CaptureWorldDepth(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv)
    {
        if (!WantsDepth() || !dsv) return;
        UINT w = s_w, h = s_h;
        if (!w) ViewSize(dsv, w, h); // the pack runs without Post's own textures
        s_depthA.Copy(dev, ctx, dsv, w, h);
    }

    ID3D11ShaderResourceView* s_packHand = nullptr; // this frame's hand-only depth (first person), for overlays drawn after the pack
    bool s_packHandMs = false;
    bool ApplyPack(ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, ID3D11DepthStencilView* worldDsv, bool handPass)
    {
        s_packHand = nullptr;
        if (!PackOn() || !worldDsv) return false;
        PackRuntime::Frame f = s_packFrame;
        if (!World::WorldCamera(f.view, f.proj)) return false;
        const World::Vec3 eye = World::ViewPos();
        f.viewPos[0] = eye.x, f.viewPos[1] = eye.y, f.viewPos[2] = eye.z;
        UINT w = 0, h = 0;
        ViewSize(worldDsv, w, h);
        // B = depth now: the hand alone after a first-person hand pass (A then holds the world), else the world.
        if (!s_depthB.Copy(dev, ctx, worldDsv, w, h)) return false;
        const bool hand = handPass && s_depthA.valid && s_depthA.desc.SampleDesc.Count == s_depthB.desc.SampleDesc.Count &&
                          s_depthA.desc.Format == s_depthB.desc.Format;
        const bool colorMs = s_colorMs.valid && s_colorMs.desc.SampleDesc.Count == s_depthB.desc.SampleDesc.Count &&
                             s_colorMs.desc.Width == s_depthB.desc.Width && s_colorMs.desc.Height == s_depthB.desc.Height;
        s_packHand = hand ? s_depthB.srv : nullptr, s_packHandMs = s_depthB.desc.SampleDesc.Count > 1;
        return PackRuntime::Apply(dev, ctx, swap, hand ? s_depthA.srv : s_depthB.srv, hand ? s_depthB.srv : nullptr, s_depthB.desc, f,
                                  colorMs ? s_colorMs.srv : nullptr);
    }
    ID3D11ShaderResourceView* PackHandDepth(bool* ms)
    {
        if (ms) *ms = s_packHandMs;
        return s_packHand;
    }

    void Apply(ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, ID3D11DepthStencilView* worldDsv, float time)
    {
        const bool grade = GradeOn();
        bool fog = FogOn(), light = LightOn();
        if ((!fog && !grade && !light) || s_failed) return;
        if (!s_vs && !CreatePipeline(dev))
        {
            s_failed = true;
            return;
        }
        ID3D11Texture2D* back = nullptr;
        if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return;
        D3D11_TEXTURE2D_DESC desc;
        back->GetDesc(&desc);
        if (desc.SampleDesc.Count != 1 || ((desc.Width != s_w || desc.Height != s_h || desc.Format != s_format || !s_frame) && !CreateTextures(dev, desc)))
        {
            ReleaseTextures();
            back->Release();
            return;
        }
        // Fog / light: B = depth now (hand only after a first-person hand pass, else the world).
        const bool depth = (fog || light) && s_a > 0.f && s_depthB.Copy(dev, ctx, worldDsv, s_w, s_h);
        fog = fog && depth, light = light && depth;
        if (!fog && !grade && !light) { back->Release(); return; }
        const bool hasA = depth && s_depthA.valid && s_depthA.desc.SampleDesc.Count == s_depthB.desc.SampleDesc.Count;
        const int ms = depth && s_depthB.desc.SampleDesc.Count > 1 ? 1 : 0;
        const bool bloom = grade && s_grade.bloom > 0.f;

        const Fog& f = s_fog;
        const Grade& g = s_grade;
        const Light& l = s_light;
        float cb[48] = {
            1.f / s_w, 1.f / s_h, time, 0.f,
            s_a, s_b, s_xs, s_ys,
            std::max(f.distance, 1.f), 1.f + (1.f - std::clamp(f.softness, 0.f, 1.f)) * 7.f, f.opacity, f.sky,
            f.color[0], f.color[1], f.color[2], f.pitch * 3.14159265f / 180.f,
            fog ? 1.f : 0.f, hasA ? 1.f : 0.f, 1.f, 1.f,
            g.exposure, g.contrast, g.saturation, g.temperature,
            g.tint, g.lift, bloom ? g.bloom : 0.f, g.bloomThreshold,
            g.shadows[0], g.shadows[1], g.shadows[2], grade ? g.vignette : 0.f,
            g.highlights[0], g.highlights[1], g.highlights[2], grade ? g.grain : 0.f,
            grade ? g.sharpen : 0.f, grade ? 1.f : 0.f, 0.f, 0.f,
            l.color[0], l.color[1], l.color[2], light ? std::clamp(l.strength, 0.f, 2.f) : 0.f,
            std::max(l.radius, 1.f), l.flicker, depth ? 1.f : 0.f, 0.f,
        };

        ctx->CopyResource(s_frame, back);
        StateBackup saved;
        saved.Save(ctx);
        ctx->RSSetState(s_raster);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(s_noDepth, 0);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(s_vs, nullptr, 0);
        ctx->PSSetSamplers(0, 1, &s_linear);
        ctx->PSSetConstantBuffers(0, 1, &s_cb);
        ID3D11ShaderResourceView* dA = depth ? (hasA ? s_depthA.srv : s_depthB.srv) : nullptr;
        ID3D11ShaderResourceView* dB = depth ? s_depthB.srv : nullptr;
        if (bloom)
        {
            const UINT bw = std::max(1u, s_w / 4), bh = std::max(1u, s_h / 4);
            Upload(ctx, cb);
            ID3D11ShaderResourceView* in[4] = {s_frameSrv, dA, dB, nullptr};
            Pass(ctx, s_bloomRtv[0], bw, bh, s_psBright[ms], in);
            // Two blur rounds, the second wider: soft glow without a big kernel.
            for (int round = 0; round < 2; ++round)
                for (int axis = 0; axis < 2; ++axis)
                {
                    cb[19] = round ? 2.5f : 1.f;
                    cb[38] = axis == 0 ? 1.f / bw : 0.f;
                    cb[39] = axis == 1 ? 1.f / bh : 0.f;
                    Upload(ctx, cb);
                    ID3D11ShaderResourceView* src[4] = {nullptr, nullptr, nullptr, s_bloomSrv[axis]};
                    Pass(ctx, s_bloomRtv[1 - axis], bw, bh, s_psBlur, src);
                }
        }
        Upload(ctx, cb);
        ID3D11ShaderResourceView* in[4] = {s_frameSrv, dA, dB, bloom ? s_bloomSrv[0] : nullptr};
        Pass(ctx, s_outRtv, s_w, s_h, s_psFinal[ms], in);
        saved.Restore(ctx);
        ctx->CopyResource(back, s_out);
        back->Release();
    }

    void Release()
    {
        ReleaseTextures();
        s_depthA.Release(), s_depthB.Release(), s_colorMs.Release();
        SafeRelease(s_vs), SafeRelease(s_psBlur), SafeRelease(s_cb), SafeRelease(s_linear), SafeRelease(s_raster), SafeRelease(s_noDepth);
        for (int i = 0; i < 2; ++i) SafeRelease(s_psBright[i]), SafeRelease(s_psFinal[i]);
        s_failed = false;
    }
}
