#include "blur.h"
#include "menu.h"
#include <algorithm>
#include <string>
#include <d3d11.h>
#include "blur_vs.h"
#include "blur_psCopy.h"
#include "blur_psSaturate.h"
#include "blur_psCamera.h"
#include "blur_psNatural.h"
#include "blur_psMask.h"
#include "blur_psDepthMs.h"
#include "blur_psDepthOne.h"
#include <cmath>
#include <cstring>

namespace
{
    ID3D11VertexShader* s_vs;
    ID3D11PixelShader* s_psCopy;   // classic: copy the frame (blended into the accumulation)
    ID3D11PixelShader* s_psSaturate;
    ID3D11PixelShader* s_psCamera; // camera: directional blur
    ID3D11PixelShader *s_psNatural, *s_psMask; // natural: the same along one refresh of the monitor, like an eye sees it
    ID3D11PixelShader *s_psDepthMs, *s_psDepthOne; // depth with several samples / one, and the hand's, into s_plain
    ID3D11ShaderResourceView* s_handSrv;           // not owned, like s_depthSrv
    ID3D11Texture2D* s_plain;
    ID3D11ShaderResourceView* s_plainSrv;
    ID3D11RenderTargetView* s_plainRtv;
    ID3D11Texture2D* s_mask;                   // ... and what of the image doesn't take part
    ID3D11ShaderResourceView* s_maskSrv;
    ID3D11RenderTargetView* s_maskRtv;
    ID3D11Buffer* s_cb;
    ID3D11SamplerState *s_point, *s_linear;
    ID3D11BlendState* s_blend;
    ID3D11RasterizerState* s_raster;
    ID3D11DepthStencilState* s_noDepth;

    // s_frame: copy of the back buffer (shader input). s_temp: camera blur output.
    // s_accum: classic accumulation history. All share the back buffer's size/format.
    ID3D11Texture2D *s_frame, *s_temp, *s_accum;
    ID3D11ShaderResourceView* s_frameSrv;
    ID3D11RenderTargetView *s_tempRtv, *s_accumRtv;
    UINT s_width, s_height;
    DXGI_FORMAT s_format = DXGI_FORMAT_UNKNOWN;
    bool s_primed, s_failed;

    // Depth (cinematic style): a view the caller owns, valid for this frame.
    ID3D11ShaderResourceView* s_depthSrv;
    float s_depthA = 0.f, s_depthB = 0.f;

    template <class T>
    void SafeRelease(T*& p)
    {
        if (p) p->Release();
        p = nullptr;
    }

    struct Constants // cbuffer Blur
    {
        float rotation[3][4], translation[4], proj[4], flags[4], lastProj[4], natural[4], axes[3][4];
        float lo[MotionBlur::kMaxActors][4], hi[MotionBlur::kMaxActors][4], tags[MotionBlur::kMaxTags][8];
    };

    bool CreatePipeline(ID3D11Device* dev)
    {
        dev->CreateVertexShader(blur_vs, sizeof(blur_vs), nullptr, &s_vs);
        dev->CreatePixelShader(blur_psCopy, sizeof(blur_psCopy), nullptr, &s_psCopy);
        dev->CreatePixelShader(blur_psSaturate, sizeof(blur_psSaturate), nullptr, &s_psSaturate);
        dev->CreatePixelShader(blur_psCamera, sizeof(blur_psCamera), nullptr, &s_psCamera);
        dev->CreatePixelShader(blur_psNatural, sizeof(blur_psNatural), nullptr, &s_psNatural);
        dev->CreatePixelShader(blur_psMask, sizeof(blur_psMask), nullptr, &s_psMask);
        dev->CreatePixelShader(blur_psDepthMs, sizeof(blur_psDepthMs), nullptr, &s_psDepthMs);
        dev->CreatePixelShader(blur_psDepthOne, sizeof(blur_psDepthOne), nullptr, &s_psDepthOne);

        D3D11_BUFFER_DESC cbd = {};
        cbd.ByteWidth = sizeof(Constants);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        dev->CreateBuffer(&cbd, nullptr, &s_cb);

        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        dev->CreateSamplerState(&sd, &s_point);
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; // sub-pixel taps blend smoothly
        dev->CreateSamplerState(&sd, &s_linear);

        D3D11_BLEND_DESC bd = {};
        auto& rt = bd.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
        rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_BLEND_FACTOR;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        dev->CreateBlendState(&bd, &s_blend);

        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        dev->CreateRasterizerState(&rd, &s_raster);

        D3D11_DEPTH_STENCIL_DESC dd = {};
        dd.DepthEnable = FALSE;
        dev->CreateDepthStencilState(&dd, &s_noDepth);
        return s_vs && s_psCopy && s_psSaturate && s_psCamera && s_psNatural && s_psMask && s_psDepthMs && s_psDepthOne && s_cb && s_point && s_linear && s_blend && s_raster && s_noDepth;
    }

    void ReleaseTextures()
    {
        SafeRelease(s_frameSrv);
        SafeRelease(s_tempRtv);
        SafeRelease(s_accumRtv);
        SafeRelease(s_frame);
        SafeRelease(s_temp);
        SafeRelease(s_accum);
        SafeRelease(s_maskSrv);
        SafeRelease(s_maskRtv);
        SafeRelease(s_mask);
        SafeRelease(s_plainSrv);
        SafeRelease(s_plainRtv);
        SafeRelease(s_plain);
        s_primed = false;
    }

    // Typeless storage (CopyResource-compatible with the back buffer) + typed views.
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
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = back.Width;
        td.Height = back.Height;
        td.MipLevels = td.ArraySize = 1;
        td.Format = storage;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_frame)) || FAILED(dev->CreateTexture2D(&td, nullptr, &s_temp)) ||
            FAILED(dev->CreateTexture2D(&td, nullptr, &s_accum)))
            return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
        sv.Format = view;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        D3D11_RENDER_TARGET_VIEW_DESC rv = {};
        rv.Format = view;
        rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(dev->CreateShaderResourceView(s_frame, &sv, &s_frameSrv)) || FAILED(dev->CreateRenderTargetView(s_temp, &rv, &s_tempRtv)) ||
            FAILED(dev->CreateRenderTargetView(s_accum, &rv, &s_accumRtv)))
            return false;
        td.Format = DXGI_FORMAT_R8G8_UNORM;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_mask)) || FAILED(dev->CreateShaderResourceView(s_mask, nullptr, &s_maskSrv)) ||
            FAILED(dev->CreateRenderTargetView(s_mask, nullptr, &s_maskRtv)))
            return false;
        td.Format = DXGI_FORMAT_R32_FLOAT;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_plain)) || FAILED(dev->CreateShaderResourceView(s_plain, nullptr, &s_plainSrv)) ||
            FAILED(dev->CreateRenderTargetView(s_plain, nullptr, &s_plainRtv)))
            return false;
        s_width = back.Width;
        s_height = back.Height;
        s_format = back.Format;
        Log("blur: buffers %ux%u format %d", s_width, s_height, back.Format);
        return true;
    }

    // Everything a pass touches, restored afterwards so the game's rendering is unaffected.
    struct StateBackup
    {
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        UINT viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ID3D11RasterizerState* raster = nullptr;
        ID3D11BlendState* blend = nullptr;
        FLOAT blendFactor[4];
        UINT sampleMask = 0;
        ID3D11DepthStencilState* depth = nullptr;
        UINT stencilRef = 0;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11ShaderResourceView* srv[3] = {};
        ID3D11SamplerState* samplers[2] = {};
        ID3D11Buffer* cb = nullptr;
        ID3D11InputLayout* layout = nullptr;
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

        void Save(ID3D11DeviceContext* c)
        {
            c->OMGetRenderTargets(1, &rtv, &dsv);
            c->RSGetViewports(&viewportCount, viewports);
            c->RSGetState(&raster);
            c->OMGetBlendState(&blend, blendFactor, &sampleMask);
            c->OMGetDepthStencilState(&depth, &stencilRef);
            c->VSGetShader(&vs, nullptr, nullptr);
            c->PSGetShader(&ps, nullptr, nullptr);
            c->PSGetShaderResources(0, 3, srv);
            c->PSGetSamplers(0, 2, samplers);
            c->PSGetConstantBuffers(0, 1, &cb);
            c->IAGetInputLayout(&layout);
            c->IAGetPrimitiveTopology(&topology);
        }
        void Restore(ID3D11DeviceContext* c)
        {
            c->OMSetRenderTargets(1, &rtv, dsv);
            c->RSSetViewports(viewportCount, viewports);
            c->RSSetState(raster);
            c->OMSetBlendState(blend, blendFactor, sampleMask);
            c->OMSetDepthStencilState(depth, stencilRef);
            c->VSSetShader(vs, nullptr, 0);
            c->PSSetShader(ps, nullptr, 0);
            c->PSSetShaderResources(0, 3, srv);
            c->PSSetSamplers(0, 2, samplers);
            c->PSSetConstantBuffers(0, 1, &cb);
            c->IASetInputLayout(layout);
            c->IASetPrimitiveTopology(topology);
            SafeRelease(rtv); SafeRelease(dsv); SafeRelease(raster); SafeRelease(blend); SafeRelease(depth);
            SafeRelease(vs); SafeRelease(ps); SafeRelease(srv[0]); SafeRelease(srv[1]); SafeRelease(srv[2]);
            SafeRelease(samplers[0]); SafeRelease(samplers[1]); SafeRelease(cb); SafeRelease(layout);
        }
    };

    // Shared setup: pipeline + buffers matching the back buffer. Returns the back buffer (caller releases).
    ID3D11Texture2D* Prepare(ID3D11Device* dev, ID3D11Texture2D* backBuffer)
    {
        if (s_failed) return nullptr;
        if (!s_vs && !CreatePipeline(dev))
        {
            s_failed = true;
            return nullptr;
        }
        ID3D11Texture2D* back = nullptr;
        if (!(back = backBuffer) || (back->AddRef(), false)) return nullptr;
        D3D11_TEXTURE2D_DESC desc;
        back->GetDesc(&desc);
        if (desc.SampleDesc.Count != 1) { back->Release(); return nullptr; } // flip model is never MSAA
        if ((desc.Width != s_width || desc.Height != s_height || desc.Format != s_format || !s_frame) && !CreateTextures(dev, desc))
        {
            back->Release();
            ReleaseTextures();
            s_failed = true;
            Log("blur: could not create buffers for format %d", desc.Format);
            return nullptr;
        }
        return back;
    }

    void FullscreenPass(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, ID3D11PixelShader* ps, ID3D11SamplerState* sampler,
                        ID3D11ShaderResourceView* depth, ID3D11BlendState* blend, const FLOAT* blendFactor, ID3D11ShaderResourceView* mask = nullptr)
    {
        StateBackup saved;
        saved.Save(ctx);
        D3D11_VIEWPORT vp = {0, 0, static_cast<float>(s_width), static_cast<float>(s_height), 0, 1};
        ctx->OMSetRenderTargets(1, &target, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(s_raster);
        ctx->OMSetBlendState(blend, blendFactor, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(s_noDepth, 0);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(s_vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ID3D11ShaderResourceView* srvs[3] = {s_frameSrv, depth, mask};
        ctx->PSSetShaderResources(0, 3, srvs);
        ID3D11SamplerState* samplers[2] = {sampler, s_point};
        ctx->PSSetSamplers(0, 2, samplers);
        ctx->PSSetConstantBuffers(0, 1, &s_cb);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none[3] = {};
        ctx->PSSetShaderResources(0, 3, none); // unbind before s_frame / depth are written again
        saved.Restore(ctx);
    }
}

namespace MotionBlur
{
    void Reset() { s_primed = false; }
    static bool s_debugDepth = false;
    void DebugDepth() { s_debugDepth = true; }
    static void LogDepth(ID3D11Device* dev, ID3D11DeviceContext* ctx, const CameraParams& p)
    {
        s_debugDepth = false;
        ID3D11Texture2D* read[2] = {};
        ID3D11Texture2D* from[2] = {s_plain, s_mask};
        D3D11_MAPPED_SUBRESOURCE m[2] = {};
        bool ok = true;
        for (int i = 0; i < 2 && ok; ++i)
        {
            D3D11_TEXTURE2D_DESC d;
            from[i]->GetDesc(&d);
            d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ok = SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &read[i]));
            if (ok) ctx->CopyResource(read[i], from[i]), ok = SUCCEEDED(ctx->Map(read[i], 0, D3D11_MAP_READ, 0, &m[i]));
        }
        Log("blurdepth: a %.6f b %.6f, scale %.3f %.3f, third person %d, %d actors, strength %.2f", s_depthA, s_depthB, p.xScale, p.yScale, p.thirdPerson, p.actors, p.strength);
        for (int i = 0; i < std::min(p.actors, 3); ++i) Log("blurdepth: actor %.2f %.2f %.2f .. %.2f %.2f %.2f", p.lo[i][0], p.lo[i][1], p.lo[i][2], p.hi[i][0], p.hi[i][1], p.hi[i][2]);
        Log("blurdepth: right %.2f %.2f %.2f up %.2f %.2f %.2f forward %.2f %.2f %.2f", p.axes[0], p.axes[1], p.axes[2], p.axes[3], p.axes[4], p.axes[5], p.axes[6], p.axes[7], p.axes[8]);
        for (int y = 1; y < 10 && ok; ++y)
        {
            std::string line;
            for (int x = 1; x < 10; ++x)
            {
                const UINT px = s_width * x / 10, py = s_height * y / 10;
                const float d = reinterpret_cast<const float*>(static_cast<const uint8_t*>(m[0].pData) + py * m[0].RowPitch)[px], den = d - s_depthA;
                const uint8_t* k = static_cast<const uint8_t*>(m[1].pData) + py * m[1].RowPitch + px * 2;
                char t[64];
                snprintf(t, sizeof t, " %.5f=%.1f/%d%d", d, std::fabs(den) > 1e-7f ? s_depthB / den : 9999.f, k[0] / 255, k[1] / 255);
                line += t;
            }
            Log("blurdepth: %d%%:%s", y * 10, line.c_str());
        }
        for (int i = 0; i < 2; ++i)
        {
            if (m[i].pData) ctx->Unmap(read[i], 0);
            SafeRelease(read[i]);
        }
    }
    void SetDepth(ID3D11ShaderResourceView* depth, float a, float b, ID3D11ShaderResourceView* hand)
    {
        s_depthSrv = depth, s_handSrv = hand, s_depthA = a, s_depthB = b;
    }

    void ApplyCamera(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, const CameraParams& p)
    {
        if (!p.moving) return; // camera still: nothing to blur, no GPU work
        ID3D11Texture2D* back = Prepare(dev, backBuffer);
        if (!back) return;
        const bool depth = p.useDepth && s_depthSrv;
        if (depth)
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC d;
            s_depthSrv->GetDesc(&d);
            const bool several = d.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DMS;
            FullscreenPass(ctx, s_plainRtv, several ? s_psDepthMs : s_psDepthOne, s_point, s_depthSrv, nullptr, nullptr, s_handSrv);
            s_depthSrv = s_plainSrv, s_handSrv = nullptr;
        }
        Constants c = {};
        for (int i = 0; i < 9; ++i) c.rotation[i / 3][i % 3] = p.m[i], c.axes[i / 3][i % 3] = p.axes[i];
        for (int i = 0; i < 3 && depth; ++i) c.translation[i] = p.t[i];
        c.proj[0] = p.xScale, c.proj[1] = p.yScale, c.proj[2] = s_depthA, c.proj[3] = s_depthB;
        c.flags[0] = p.natural ? 0.4f : 0.12f, c.flags[1] = depth ? 1.f : 0.f, c.flags[2] = static_cast<float>(p.tags), c.flags[3] = p.ownTag ? 1.f : 0.f;
        c.lastProj[0] = p.lastXScale, c.lastProj[1] = p.lastYScale;
        c.natural[0] = p.strength, c.natural[1] = p.thirdPerson ? 1.f : 0.f, c.natural[2] = static_cast<float>(p.actors);
        memcpy(c.lo, p.lo, sizeof c.lo), memcpy(c.hi, p.hi, sizeof c.hi), memcpy(c.tags, p.tag, sizeof c.tags);
        const auto constants = [&](float step) {
            c.natural[3] = step;
            D3D11_MAPPED_SUBRESOURCE mapped;
            if (FAILED(ctx->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
            memcpy(mapped.pData, &c, sizeof c);
            ctx->Unmap(s_cb, 0);
        };
        const auto pass = [&](ID3D11PixelShader* ps, float step) {
            constants(step);
            ctx->CopyResource(s_frame, back);
            FullscreenPass(ctx, s_tempRtv, ps, s_linear, depth ? s_depthSrv : nullptr, nullptr, nullptr, depth && p.natural ? s_maskSrv : nullptr);
            ctx->CopyResource(back, s_temp);
        };
        if (!p.natural) pass(s_psCamera, 0.f);
        else if (!depth) pass(s_psNatural, 0.f);
        else
        {
            constants(0.f);
            FullscreenPass(ctx, s_maskRtv, s_psMask, s_point, s_depthSrv, nullptr, nullptr);
            if (s_debugDepth) LogDepth(dev, ctx, p);
            if (p.thirdPerson) pass(s_psNatural, 0.f);
            else pass(s_psNatural, 1.f), pass(s_psNatural, 2.f);
        }
        back->Release();
    }

    void ApplyClassic(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, float keep, float dt)
    {
        if (keep <= 0.f) return;
        ID3D11Texture2D* back = Prepare(dev, backBuffer);
        if (!back) return;
        if (!s_primed)
        {
            ctx->CopyResource(s_accum, back); // start the trail from the current frame
            s_primed = true;
        }
        else
        {
            ctx->CopyResource(s_frame, back);
            // Weight of the new frame, frame-rate independent: keep^(dt*60) of the history survives.
            const float w = 1.f - std::pow(keep, std::fmax(dt, 0.f) * 60.f);
            const FLOAT factor[4] = {w, w, w, w};
            FullscreenPass(ctx, s_accumRtv, s_psCopy, s_point, nullptr, s_blend, factor);
        }
        ctx->CopyResource(back, s_accum);
        back->Release();
    }

    void Saturate(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, float amount)
    {
        ID3D11Texture2D* back = Prepare(dev, image);
        if (!back) return;
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(ctx->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            Constants c = {};
            c.natural[0] = amount;
            memcpy(mapped.pData, &c, sizeof c);
            ctx->Unmap(s_cb, 0);
            ctx->CopyResource(s_frame, back);
            FullscreenPass(ctx, s_tempRtv, s_psSaturate, s_point, nullptr, nullptr, nullptr);
            ctx->CopyResource(back, s_temp);
        }
        back->Release();
    }

    void Put(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, ID3D11RenderTargetView* target)
    {
        ID3D11Texture2D* from = Prepare(dev, image);
        if (!from) return;
        ctx->CopyResource(s_frame, from);
        FullscreenPass(ctx, target, s_psCopy, s_point, nullptr, nullptr, nullptr);
        from->Release();
    }

    static ID3D11Texture2D* s_held;
    void DropHeld() { SafeRelease(s_held); }

    void Hold(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* image)
    {
        DropHeld();
        ID3D11Texture2D* from = Prepare(dev, image);
        if (!from) return;
        D3D11_TEXTURE2D_DESC desc;
        s_frame->GetDesc(&desc);
        if (SUCCEEDED(dev->CreateTexture2D(&desc, nullptr, &s_held))) ctx->CopyResource(s_held, from);
        from->Release();
    }

    void PutHeld(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, ID3D11RenderTargetView* target, float alpha)
    {
        if (!s_held) return;
        ID3D11Texture2D* from = Prepare(dev, image);
        if (!from) return;
        from->Release();
        D3D11_TEXTURE2D_DESC now, held;
        s_frame->GetDesc(&now), s_held->GetDesc(&held);
        if (now.Width != held.Width || now.Height != held.Height || now.Format != held.Format) return DropHeld(); // resized meanwhile
        ctx->CopyResource(s_frame, s_held);
        const FLOAT factor[4] = {alpha, alpha, alpha, alpha};
        FullscreenPass(ctx, target, s_psCopy, s_point, nullptr, alpha < 1.f ? s_blend : nullptr, factor);
    }

    void Release()
    {
        DropHeld();
        ReleaseTextures();
        SafeRelease(s_vs);
        SafeRelease(s_psCopy);
        SafeRelease(s_psSaturate);
        SafeRelease(s_psCamera);
        SafeRelease(s_psNatural);
        SafeRelease(s_psMask);
        SafeRelease(s_psDepthMs);
        SafeRelease(s_psDepthOne);
        s_depthSrv = nullptr;
        SafeRelease(s_cb);
        SafeRelease(s_point);
        SafeRelease(s_linear);
        SafeRelease(s_blend);
        SafeRelease(s_raster);
        SafeRelease(s_noDepth);
        s_width = s_height = 0;
        s_format = DXGI_FORMAT_UNKNOWN;
    }
}
