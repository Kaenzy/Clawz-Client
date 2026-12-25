#include "blur.h"
#include "menu.h"
#include <d3dcompiler.h>
#include <cmath>
#include <cstring>

namespace
{
    ID3D11VertexShader* s_vs;
    ID3D11PixelShader* s_psCopy;   // classic: copy the frame (blended into the accumulation)
    ID3D11PixelShader* s_psCamera; // camera: directional blur
    ID3D11PixelShader* s_psNatural; // natural: the same along one refresh of the monitor, like an eye sees it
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

    const char* kShader = R"(
        struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
        V vs(uint id : SV_VertexID)
        {
            V o;
            o.uv = float2((id << 1) & 2, id & 2);
            o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
            return o;
        }

        Texture2D frame : register(t0);
        Texture2D depthTex : register(t1);
        SamplerState smp : register(s0);
        SamplerState pointSmp : register(s1);

        float4 psCopy(V i) : SV_Target { return frame.Sample(smp, i.uv); }

        cbuffer Blur : register(b0)
        {
            float4 m0, m1, m2;   // current view -> previous view rotation rows
            float4 trans;        // translation (xyz)
            float4 proj;         // xScale, yScale, depthA, depthB
            float4 flags;        // maxLen, useDepth
        };

        // Interleaved gradient noise (Jimenez 2014): per-pixel jitter that hides sample banding.
        float Ign(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }

        float Distance(float2 uv)
        {
            float den = depthTex.SampleLevel(pointSmp, uv, 0).r - proj.z; // 0 = the sky
            float z = abs(den) > 1e-7 ? proj.w / den : 2048.0;
            return z > 0.0 ? clamp(z, 0.05, 2048.0) : 2048.0;
        }
        float World(float z) { return smoothstep(0.6, 1.4, z); } // 0 = the hand, which moves with the camera

        // Reproject a pixel (distance z) into the previous camera; its screen motion is the blur vector.
        float2 Motion(float2 uv, float z)
        {
            float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
            float3 p = float3(ndc.x * z / proj.x, ndc.y * z / proj.y, z);
            float3 q = float3(dot(m0.xyz, p), dot(m1.xyz, p), dot(m2.xyz, p)) + trans.xyz * World(z);
            q.z = max(q.z, 0.05);
            float2 prev = float2(q.x * proj.x / q.z, q.y * proj.y / q.z);
            float2 vel = (ndc - prev) * float2(0.5, -0.5);
            float len = length(vel);
            return len > flags.x ? vel * (flags.x / len) : vel;
        }

        // Natural: every pixel is the average of its way during one refresh, all parts of it equally (what the eye does with
        // a screen that shows more), in linear light, with as many samples as the way is long. The hand stays sharp.
        float4 psNatural(V i) : SV_Target
        {
            float2 vel;
            if (flags.y > 0.5)
            {
                float2 px = fwidth(i.uv); // the nearest neighbour counts, so edges move with what is in front
                float z = min(Distance(i.uv), min(min(Distance(i.uv + float2(px.x, 0)), Distance(i.uv - float2(px.x, 0))),
                                                  min(Distance(i.uv + float2(0, px.y)), Distance(i.uv - float2(0, px.y)))));
                vel = Motion(i.uv, z) * World(z);
            }
            else vel = Motion(i.uv, 2048.0);
            float len = length(vel);
            if (len < 3e-5) return frame.SampleLevel(smp, i.uv, 0); // with its alpha: the game may put the image over another one
            int count = clamp((int)ceil(len * 250.0), 6, 100);
            float3 sum = 0;
            [loop] for (int k = 0; k < count; ++k)
            {
                float3 c = frame.SampleLevel(smp, i.uv + vel * ((k + Ign(i.pos.xy + float2(k, k * 1.4))) / count - 0.5), 0).rgb;
                sum += c * c;
            }
            return float4(sqrt(sum / count), frame.SampleLevel(smp, i.uv, 0).a);
        }

        float4 psCamera(V i) : SV_Target
        {
            float2 vel = Motion(i.uv, flags.y > 0.5 ? Distance(i.uv) : 1.0);
            if (dot(vel, vel) < 1e-9) return frame.SampleLevel(smp, i.uv, 0); // with its alpha: the game may put the image over another one

            float jitter = (Ign(i.pos.xy) - 0.5) / 15.0;
            float3 sum = 0;
            float total = 0;
            [unroll] for (int k = 0; k < 16; ++k)
            {
                float t = k / 15.0 - 0.5 + jitter;
                float w = max(1.0 - abs(t) * 1.6, 0.05); // tent: the streak fades out softly
                sum += frame.SampleLevel(smp, i.uv + vel * t, 0).rgb * w;
                total += w;
            }
            return float4(sum / total, frame.SampleLevel(smp, i.uv, 0).a);
        }
    )";

    bool CreatePipeline(ID3D11Device* dev)
    {
        ID3DBlob *vsb = nullptr, *pcb = nullptr, *pmb = nullptr, *pnb = nullptr, *err = nullptr;
        auto compile = [&](const char* entry, const char* target, ID3DBlob** out) {
            return SUCCEEDED(D3DCompile(kShader, strlen(kShader), "blur", nullptr, nullptr, entry, target,
                                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err));
        };
        if (!compile("vs", "vs_4_0", &vsb) || !compile("psCopy", "ps_4_0", &pcb) || !compile("psCamera", "ps_4_0", &pmb) || !compile("psNatural", "ps_4_0", &pnb))
        {
            Log("blur: shader compile failed: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            SafeRelease(err);
            SafeRelease(vsb);
            SafeRelease(pcb);
            SafeRelease(pmb);
            return false;
        }
        dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &s_vs);
        dev->CreatePixelShader(pcb->GetBufferPointer(), pcb->GetBufferSize(), nullptr, &s_psCopy);
        dev->CreatePixelShader(pmb->GetBufferPointer(), pmb->GetBufferSize(), nullptr, &s_psCamera);
        dev->CreatePixelShader(pnb->GetBufferPointer(), pnb->GetBufferSize(), nullptr, &s_psNatural);
        vsb->Release();
        pcb->Release();
        pmb->Release();
        pnb->Release();

        D3D11_BUFFER_DESC cbd = {};
        cbd.ByteWidth = 6 * 16;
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
        return s_vs && s_psCopy && s_psCamera && s_psNatural && s_cb && s_point && s_linear && s_blend && s_raster && s_noDepth;
    }

    void ReleaseTextures()
    {
        SafeRelease(s_frameSrv);
        SafeRelease(s_tempRtv);
        SafeRelease(s_accumRtv);
        SafeRelease(s_frame);
        SafeRelease(s_temp);
        SafeRelease(s_accum);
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
        ID3D11ShaderResourceView* srv[2] = {};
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
            c->PSGetShaderResources(0, 2, srv);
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
            c->PSSetShaderResources(0, 2, srv);
            c->PSSetSamplers(0, 2, samplers);
            c->PSSetConstantBuffers(0, 1, &cb);
            c->IASetInputLayout(layout);
            c->IASetPrimitiveTopology(topology);
            SafeRelease(rtv); SafeRelease(dsv); SafeRelease(raster); SafeRelease(blend); SafeRelease(depth);
            SafeRelease(vs); SafeRelease(ps); SafeRelease(srv[0]); SafeRelease(srv[1]);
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
                        ID3D11ShaderResourceView* depth, ID3D11BlendState* blend, const FLOAT* blendFactor)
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
        ID3D11ShaderResourceView* srvs[2] = {s_frameSrv, depth};
        ctx->PSSetShaderResources(0, 2, srvs);
        ID3D11SamplerState* samplers[2] = {sampler, s_point};
        ctx->PSSetSamplers(0, 2, samplers);
        ctx->PSSetConstantBuffers(0, 1, &s_cb);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none[2] = {};
        ctx->PSSetShaderResources(0, 2, none); // unbind before s_frame / depth are written again
        saved.Restore(ctx);
    }
}

namespace MotionBlur
{
    void Reset() { s_primed = false; }
    void SetDepth(ID3D11ShaderResourceView* depth, float a, float b)
    {
        s_depthSrv = depth, s_depthA = a, s_depthB = b;
    }

    void ApplyCamera(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, const CameraParams& p)
    {
        if (!p.moving) return; // camera still: nothing to blur, no GPU work
        ID3D11Texture2D* back = Prepare(dev, backBuffer);
        if (!back) return;
        const bool depth = p.useDepth && s_depthSrv;
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(ctx->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            const float data[24] = {
                p.m[0], p.m[1], p.m[2], 0.f,
                p.m[3], p.m[4], p.m[5], 0.f,
                p.m[6], p.m[7], p.m[8], 0.f,
                depth ? p.t[0] : 0.f, depth ? p.t[1] : 0.f, depth ? p.t[2] : 0.f, 0.f,
                p.xScale, p.yScale, s_depthA, s_depthB,
                p.natural ? 0.4f : 0.12f, depth ? 1.f : 0.f, 0.f, 0.f,
            };
            memcpy(mapped.pData, data, sizeof data);
            ctx->Unmap(s_cb, 0);
        }
        ctx->CopyResource(s_frame, back);
        FullscreenPass(ctx, s_tempRtv, p.natural ? s_psNatural : s_psCamera, s_linear, depth ? s_depthSrv : nullptr, nullptr, nullptr);
        ctx->CopyResource(back, s_temp);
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

    void Put(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, ID3D11RenderTargetView* target)
    {
        ID3D11Texture2D* from = Prepare(dev, image);
        if (!from) return;
        ctx->CopyResource(s_frame, from);
        FullscreenPass(ctx, target, s_psCopy, s_point, nullptr, nullptr, nullptr);
        from->Release();
    }

    void Release()
    {
        ReleaseTextures();
        SafeRelease(s_vs);
        SafeRelease(s_psCopy);
        SafeRelease(s_psCamera);
        SafeRelease(s_psNatural);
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
