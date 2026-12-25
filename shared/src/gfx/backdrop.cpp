// Menu backdrop blur (backdrop.h): back buffer -> half -> quarter resolution, two rounds of a 9-tap
// gaussian (linear sampling, the second wider), then composited over the back buffer.
#include "backdrop.h"
#include "menu.h"
#include <d3dcompiler.h>
#include <windows.h>
#include <algorithm>
#include <cstring>

namespace
{
    template <class T>
    void SafeRelease(T*& p)
    {
        if (p) p->Release();
        p = nullptr;
    }

    const char* kShader = R"hlsl(
        cbuffer P : register(b0)
        {
            float4 p0; // texel x, texel y (of the source), strength, unused
            float4 p1; // blur direction (texels), unused
        };
        Texture2D src : register(t0);
        Texture2D blurred : register(t1);
        SamplerState linearClamp : register(s0);

        struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
        V vs(uint id : SV_VertexID)
        {
            V o;
            o.uv = float2((id << 1) & 2, id & 2);
            o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
            return o;
        }

        // 2x2 box of bilinear taps = 4x4 texels: a clean downsample.
        float4 psDown(V i) : SV_Target
        {
            float2 t = p0.xy;
            return 0.25 * (src.Sample(linearClamp, i.uv + t * float2(-1, -1)) + src.Sample(linearClamp, i.uv + t * float2(1, -1)) +
                           src.Sample(linearClamp, i.uv + t * float2(-1, 1)) + src.Sample(linearClamp, i.uv + t * float2(1, 1)));
        }

        // 9-tap gaussian folded into 5 bilinear samples.
        float4 psBlur(V i) : SV_Target
        {
            float2 d = p1.xy;
            float4 c = src.Sample(linearClamp, i.uv) * 0.2270270270;
            c += (src.Sample(linearClamp, i.uv + d * 1.3846153846) + src.Sample(linearClamp, i.uv - d * 1.3846153846)) * 0.3162162162;
            c += (src.Sample(linearClamp, i.uv + d * 3.2307692308) + src.Sample(linearClamp, i.uv - d * 3.2307692308)) * 0.0702702703;
            return c;
        }

        // Blurred image, slightly desaturated-then-boosted ("saturate(1.1)"), alpha = strength.
        float4 psComposite(V i) : SV_Target
        {
            float3 b = blurred.Sample(linearClamp, i.uv).rgb;
            float l = dot(b, float3(0.2126, 0.7152, 0.0722));
            b = saturate(lerp(l.xxx, b, 1.1));
            return float4(b, p0.z);
        }
    )hlsl";

    ID3D11VertexShader* s_vs = nullptr;
    ID3D11PixelShader *s_psDown = nullptr, *s_psBlur = nullptr, *s_psComposite = nullptr;
    ID3D11Buffer* s_cb = nullptr;
    ID3D11SamplerState* s_linear = nullptr;
    ID3D11RasterizerState* s_raster = nullptr;
    ID3D11DepthStencilState* s_noDepth = nullptr;
    ID3D11BlendState* s_blend = nullptr;
    bool s_failed = false;

    ID3D11Texture2D* s_frame = nullptr;
    ID3D11ShaderResourceView* s_frameSrv = nullptr;
    ID3D11Texture2D* s_half = nullptr;
    ID3D11ShaderResourceView* s_halfSrv = nullptr;
    ID3D11RenderTargetView* s_halfRtv = nullptr;
    ID3D11Texture2D* s_q[2] = {};
    ID3D11ShaderResourceView* s_qSrv[2] = {};
    ID3D11RenderTargetView* s_qRtv[2] = {};
    UINT s_w = 0, s_h = 0;
    DXGI_FORMAT s_format = DXGI_FORMAT_UNKNOWN;

    bool CreatePipeline(ID3D11Device* dev)
    {
        ID3DBlob* err = nullptr;
        auto compile = [&](const char* entry, const char* target, ID3DBlob** out) {
            const bool ok = SUCCEEDED(D3DCompile(kShader, strlen(kShader), "backdrop", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err));
            if (!ok) Log("backdrop: shader %s failed: %s", entry, err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            SafeRelease(err);
            return ok;
        };
        ID3DBlob* b = nullptr;
        if (!compile("vs", "vs_4_0", &b)) return false;
        dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_vs);
        SafeRelease(b);
        struct { const char* entry; ID3D11PixelShader** out; } ps[] = {{"psDown", &s_psDown}, {"psBlur", &s_psBlur}, {"psComposite", &s_psComposite}};
        for (auto& p : ps)
        {
            if (!compile(p.entry, "ps_4_0", &b)) return false;
            dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, p.out);
            SafeRelease(b);
        }
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = 32, cbd.Usage = D3D11_USAGE_DYNAMIC, cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER, cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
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
        D3D11_BLEND_DESC bd{};
        auto& rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_SRC_ALPHA, rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA, rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ZERO, rt.DestBlendAlpha = D3D11_BLEND_ONE, rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bd, &s_blend);
        return s_vs && s_psDown && s_psBlur && s_psComposite && s_cb && s_linear && s_raster && s_noDepth && s_blend;
    }

    void ReleaseTextures()
    {
        SafeRelease(s_frameSrv), SafeRelease(s_frame);
        SafeRelease(s_halfSrv), SafeRelease(s_halfRtv), SafeRelease(s_half);
        for (int i = 0; i < 2; ++i) SafeRelease(s_qSrv[i]), SafeRelease(s_qRtv[i]), SafeRelease(s_q[i]);
        s_w = s_h = 0;
        s_format = DXGI_FORMAT_UNKNOWN;
    }

    bool Target(ID3D11Device* dev, UINT w, UINT h, ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv, ID3D11RenderTargetView** rtv)
    {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = std::max(1u, w), td.Height = std::max(1u, h), td.MipLevels = td.ArraySize = 1, td.Format = DXGI_FORMAT_R11G11B10_FLOAT;
        td.SampleDesc.Count = 1, td.Usage = D3D11_USAGE_DEFAULT, td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        return SUCCEEDED(dev->CreateTexture2D(&td, nullptr, tex)) && SUCCEEDED(dev->CreateShaderResourceView(*tex, nullptr, srv)) &&
               SUCCEEDED(dev->CreateRenderTargetView(*tex, nullptr, rtv));
    }

    bool CreateTextures(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& back)
    {
        ReleaseTextures();
        // Copy of the back buffer, viewed as UNORM (the swap chain may use a typeless format).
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
        td.SampleDesc.Count = 1, td.Usage = D3D11_USAGE_DEFAULT, td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = view, sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_frame)) || FAILED(dev->CreateShaderResourceView(s_frame, &sv, &s_frameSrv))) return false;
        if (!Target(dev, back.Width / 2, back.Height / 2, &s_half, &s_halfSrv, &s_halfRtv)) return false;
        for (int i = 0; i < 2; ++i)
            if (!Target(dev, back.Width / 4, back.Height / 4, &s_q[i], &s_qSrv[i], &s_qRtv[i])) return false;
        s_w = back.Width, s_h = back.Height, s_format = back.Format;
        return true;
    }

    void Upload(ID3D11DeviceContext* ctx, const float (&data)[8])
    {
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ctx->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        {
            memcpy(m.pData, data, sizeof data);
            ctx->Unmap(s_cb, 0);
        }
    }

    void Pass(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, UINT w, UINT h, ID3D11PixelShader* ps, ID3D11ShaderResourceView* a,
              ID3D11ShaderResourceView* b = nullptr)
    {
        const D3D11_VIEWPORT vp{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        ctx->OMSetRenderTargets(1, &target, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->PSSetShader(ps, nullptr, 0);
        ID3D11ShaderResourceView* srvs[2] = {a, b};
        ctx->PSSetShaderResources(0, 2, srvs);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none[2] = {};
        ctx->PSSetShaderResources(0, 2, none);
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
        ID3D11ShaderResourceView* srv[2] = {};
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
            c->PSGetShaderResources(0, 2, srv);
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
            c->PSSetShaderResources(0, 2, srv);
            c->PSSetSamplers(0, 1, &sampler);
            c->PSSetConstantBuffers(0, 1, &cb);
            c->IASetInputLayout(layout);
            c->IASetPrimitiveTopology(topology);
            SafeRelease(rtv), SafeRelease(dsv), SafeRelease(raster), SafeRelease(blend), SafeRelease(depth), SafeRelease(vs), SafeRelease(ps);
            for (auto& s : srv) SafeRelease(s);
            SafeRelease(sampler), SafeRelease(cb), SafeRelease(layout);
        }
    };
}

namespace Backdrop
{
    void Apply(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, ID3D11RenderTargetView* target, float strength)
    {
        if (strength <= 0.001f || s_failed || !target) return;
        if (!s_vs && !CreatePipeline(dev))
        {
            s_failed = true;
            return;
        }
        ID3D11Texture2D* back = nullptr;
        if (!(back = backBuffer) || (back->AddRef(), false)) return;
        D3D11_TEXTURE2D_DESC desc;
        back->GetDesc(&desc);
        if (desc.SampleDesc.Count != 1 || ((desc.Width != s_w || desc.Height != s_h || desc.Format != s_format || !s_frame) && !CreateTextures(dev, desc)))
        {
            ReleaseTextures();
            back->Release();
            return;
        }
        ctx->CopyResource(s_frame, back);
        back->Release();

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

        const UINT hw = std::max(1u, s_w / 2), hh = std::max(1u, s_h / 2), qw = std::max(1u, s_w / 4), qh = std::max(1u, s_h / 4);
        float cb[8] = {1.f / s_w, 1.f / s_h, strength, 0.f, 0.f, 0.f, 0.f, 0.f};
        Upload(ctx, cb);
        Pass(ctx, s_halfRtv, hw, hh, s_psDown, s_frameSrv);
        cb[0] = 1.f / hw, cb[1] = 1.f / hh;
        Upload(ctx, cb);
        Pass(ctx, s_qRtv[0], qw, qh, s_psDown, s_halfSrv);
        // The radius grows with the strength so opening the menu "focuses out" smoothly.
        for (int round = 0; round < 3; ++round)
            for (int axis = 0; axis < 2; ++axis)
            {
                const float spread = (round == 0 ? 1.f : round == 1 ? 1.8f : 2.6f) * (0.35f + 0.65f * strength);
                cb[4] = axis == 0 ? spread / qw : 0.f;
                cb[5] = axis == 1 ? spread / qh : 0.f;
                Upload(ctx, cb);
                Pass(ctx, s_qRtv[1 - axis], qw, qh, s_psBlur, s_qSrv[axis]);
            }
        ctx->OMSetBlendState(s_blend, nullptr, 0xFFFFFFFF);
        Pass(ctx, target, s_w, s_h, s_psComposite, nullptr, s_qSrv[0]);
        saved.Restore(ctx);
    }

    void Release()
    {
        ReleaseTextures();
        SafeRelease(s_vs), SafeRelease(s_psDown), SafeRelease(s_psBlur), SafeRelease(s_psComposite), SafeRelease(s_cb), SafeRelease(s_linear);
        SafeRelease(s_raster), SafeRelease(s_noDepth), SafeRelease(s_blend);
        s_failed = false;
    }
}
