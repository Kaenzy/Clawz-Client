#include "doll.h"
#include "icons.h"
#include "game.h"
#include "menu.h"
#include "state.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    struct V3 { float x, y, z; };

    V3 RotX(V3 p, float a) { const float c = std::cos(a), s = std::sin(a); return {p.x, p.y * c - p.z * s, p.y * s + p.z * c}; }
    V3 RotY(V3 p, float a) { const float c = std::cos(a), s = std::sin(a); return {p.x * c + p.z * s, p.y, -p.x * s + p.z * c}; }
    V3 RotZ(V3 p, float a) { const float c = std::cos(a), s = std::sin(a); return {p.x * c - p.y * s, p.x * s + p.y * c, p.z}; }

    constexpr float kRad = 3.14159265f / 180.f;

    template <class T>
    void SafeRelease(T*& p)
    {
        if (p) p->Release();
        p = nullptr;
    }

    struct Vertex { float pos[3], uv[2], light, tint[4]; };

    const char* kShader = R"hlsl(
        Texture2D skin : register(t0);
        Texture2DMS<float4> drawn : register(t1);
        SamplerState nearest : register(s0);
        struct V { float4 pos : SV_Position; float2 uv : UV; float light : LIGHT; float4 tint : TINT; };
        V vs(float3 pos : POSITION, float2 uv : UV, float light : LIGHT, float4 tint : TINT)
        {
            V o;
            o.pos = float4(pos, 1), o.uv = uv, o.light = light, o.tint = tint;
            return o;
        }
        float4 ps(V i) : SV_Target
        {
            float4 c = skin.Sample(nearest, i.uv);
            clip(c.a - 0.1); // see-through texels, like the game's alpha test
            return float4(lerp(c.rgb * i.light, i.tint.rgb, i.tint.a), 1);
        }
        float4 vsFull(uint id : SV_VertexID) : SV_Position { return float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 0, 1); }
        // 4 samples -> color + coverage. Empty pixels next to the model take its color (alpha 0), so scaling the
        // image leaves no dark edge.
        float4 psResolve(float4 pos : SV_Position) : SV_Target
        {
            float4 sum = 0;
            for (int s = 0; s < 4; ++s) sum += drawn.Load(int2(pos.xy), s);
            if (sum.a > 0) return float4(sum.rgb / sum.a, sum.a * 0.25);
            [loop] for (int i = 0; i < 9; ++i) sum += drawn.Load(int2(pos.xy) + int2(i % 3 - 1, i / 3 - 1), 0);
            return float4(sum.rgb / max(sum.a, 1), 0);
        }
    )hlsl";

    ID3D11Device* s_device = nullptr;
    ID3D11DeviceContext* s_context = nullptr;
    ID3D11VertexShader *s_vs = nullptr, *s_vsFull = nullptr;
    ID3D11PixelShader *s_ps = nullptr, *s_psResolve = nullptr;
    ID3D11InputLayout* s_layout = nullptr;
    ID3D11Buffer* s_vertices = nullptr;
    UINT s_vertexRoom = 0;
    ID3D11SamplerState* s_nearest = nullptr;
    ID3D11RasterizerState* s_raster = nullptr;
    ID3D11DepthStencilState *s_depthOn = nullptr, *s_depthOff = nullptr;
    bool s_failed = false;

    // One image per model on screen; kept from frame to frame.
    struct Target
    {
        UINT size = 0;
        ID3D11Texture2D *color = nullptr, *depth = nullptr, *image = nullptr;
        ID3D11RenderTargetView *colorRtv = nullptr, *imageRtv = nullptr;
        ID3D11ShaderResourceView *colorSrv = nullptr, *imageSrv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        void Release()
        {
            SafeRelease(colorRtv), SafeRelease(imageRtv), SafeRelease(colorSrv), SafeRelease(imageSrv), SafeRelease(dsv);
            SafeRelease(color), SafeRelease(depth), SafeRelease(image);
            size = 0;
        }
        bool Create(UINT px)
        {
            Release();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = td.Height = px, td.MipLevels = td.ArraySize = 1, td.Usage = D3D11_USAGE_DEFAULT;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM, td.SampleDesc.Count = 4, td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            bool ok = SUCCEEDED(s_device->CreateTexture2D(&td, nullptr, &color));
            td.Format = DXGI_FORMAT_D32_FLOAT, td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
            ok = ok && SUCCEEDED(s_device->CreateTexture2D(&td, nullptr, &depth));
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM, td.SampleDesc.Count = 1, td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            ok = ok && SUCCEEDED(s_device->CreateTexture2D(&td, nullptr, &image));
            ok = ok && SUCCEEDED(s_device->CreateRenderTargetView(color, nullptr, &colorRtv)) && SUCCEEDED(s_device->CreateShaderResourceView(color, nullptr, &colorSrv)) &&
                 SUCCEEDED(s_device->CreateDepthStencilView(depth, nullptr, &dsv)) && SUCCEEDED(s_device->CreateRenderTargetView(image, nullptr, &imageRtv)) &&
                 SUCCEEDED(s_device->CreateShaderResourceView(image, nullptr, &imageSrv));
            if (ok) size = px;
            else Release();
            return ok;
        }
    };
    Target s_targets[4];
    int s_used = 0;

    bool CreatePipeline()
    {
        if (s_vs || s_failed || !s_device) return s_vs != nullptr;
        s_failed = true;
        ID3DBlob* code[4]{};
        const char* entries[4][2] = {{"vs", "vs_4_1"}, {"ps", "ps_4_1"}, {"vsFull", "vs_4_1"}, {"psResolve", "ps_4_1"}};
        bool ok = true;
        for (int i = 0; i < 4 && ok; ++i)
        {
            ID3DBlob* err = nullptr;
            ok = SUCCEEDED(D3DCompile(kShader, strlen(kShader), "doll", nullptr, nullptr, entries[i][0], entries[i][1], D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code[i], &err));
            if (!ok) Log("doll: shader %s failed: %s", entries[i][0], err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            SafeRelease(err);
        }
        if (ok)
        {
            auto data = [&](int i) { return code[i]->GetBufferPointer(); };
            auto size = [&](int i) { return code[i]->GetBufferSize(); };
            s_device->CreatePixelShader(data(1), size(1), nullptr, &s_ps);
            s_device->CreateVertexShader(data(2), size(2), nullptr, &s_vsFull);
            s_device->CreatePixelShader(data(3), size(3), nullptr, &s_psResolve);
            const D3D11_INPUT_ELEMENT_DESC in[] = {
                {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0},
                {"UV", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0},
                {"LIGHT", 0, DXGI_FORMAT_R32_FLOAT, 0, offsetof(Vertex, light), D3D11_INPUT_PER_VERTEX_DATA, 0},
                {"TINT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, tint), D3D11_INPUT_PER_VERTEX_DATA, 0}};
            s_device->CreateInputLayout(in, 4, data(0), size(0), &s_layout);
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT, sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            s_device->CreateSamplerState(&sd, &s_nearest);
            D3D11_RASTERIZER_DESC rd{};
            rd.FillMode = D3D11_FILL_SOLID, rd.CullMode = D3D11_CULL_NONE, rd.DepthClipEnable = TRUE, rd.MultisampleEnable = TRUE;
            s_device->CreateRasterizerState(&rd, &s_raster);
            D3D11_DEPTH_STENCIL_DESC dd{};
            s_device->CreateDepthStencilState(&dd, &s_depthOff);
            dd.DepthEnable = TRUE, dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL, dd.DepthFunc = D3D11_COMPARISON_LESS;
            s_device->CreateDepthStencilState(&dd, &s_depthOn);
            if (s_ps && s_vsFull && s_psResolve && s_layout && s_nearest && s_raster && s_depthOff && s_depthOn)
                s_device->CreateVertexShader(data(0), size(0), nullptr, &s_vs);
        }
        for (ID3DBlob*& b : code) SafeRelease(b);
        s_failed = !s_vs;
        return s_vs != nullptr;
    }

    // What a pass here changes, put back afterwards.
    struct StateBackup
    {
        ID3D11DeviceContext* c;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        UINT vpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ID3D11RasterizerState* raster = nullptr;
        ID3D11BlendState* blend = nullptr;
        FLOAT factor[4];
        UINT mask = 0, ref = 0, stride = 0, offset = 0;
        ID3D11DepthStencilState* depth = nullptr;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11ShaderResourceView* srv[2] = {};
        ID3D11SamplerState* sampler = nullptr;
        ID3D11InputLayout* layout = nullptr;
        ID3D11Buffer* vb = nullptr;
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        explicit StateBackup(ID3D11DeviceContext* context) : c(context)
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
            c->IAGetInputLayout(&layout);
            c->IAGetVertexBuffers(0, 1, &vb, &stride, &offset);
            c->IAGetPrimitiveTopology(&topology);
        }
        ~StateBackup()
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
            c->IASetInputLayout(layout);
            c->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            c->IASetPrimitiveTopology(topology);
            SafeRelease(rtv), SafeRelease(dsv), SafeRelease(raster), SafeRelease(blend), SafeRelease(depth), SafeRelease(vs), SafeRelease(ps);
            SafeRelease(srv[0]), SafeRelease(srv[1]), SafeRelease(sampler), SafeRelease(layout), SafeRelease(vb);
        }
    };

    bool Upload(const std::vector<Vertex>& v)
    {
        if (v.size() > s_vertexRoom)
        {
            SafeRelease(s_vertices);
            s_vertexRoom = static_cast<UINT>(v.size() + v.size() / 2);
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = s_vertexRoom * sizeof(Vertex), bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_VERTEX_BUFFER, bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(s_device->CreateBuffer(&bd, nullptr, &s_vertices))) return s_vertexRoom = 0, false;
        }
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(s_context->Map(s_vertices, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
        memcpy(m.pData, v.data(), v.size() * sizeof(Vertex));
        s_context->Unmap(s_vertices, 0);
        return true;
    }

    ID3D11ShaderResourceView* Render(const std::vector<Vertex>& v, ImTextureID texture, UINT px)
    {
        if (s_used >= IM_ARRAYSIZE(s_targets) || v.empty() || !CreatePipeline()) return nullptr;
        Target& t = s_targets[s_used];
        if ((t.size != px && !t.Create(px)) || !Upload(v)) return nullptr;
        ++s_used;
        StateBackup saved(s_context);
        ID3D11DeviceContext* c = s_context;
        ID3D11ShaderResourceView* srvs[2] = {};
        c->PSSetShaderResources(0, 2, srvs);
        const float clear[4]{};
        const D3D11_VIEWPORT vp{0, 0, float(px), float(px), 0, 1};
        const UINT stride = sizeof(Vertex), offset = 0;
        c->OMSetRenderTargets(1, &t.colorRtv, t.dsv);
        c->ClearRenderTargetView(t.colorRtv, clear);
        c->ClearDepthStencilView(t.dsv, D3D11_CLEAR_DEPTH, 1.f, 0);
        c->RSSetViewports(1, &vp);
        c->RSSetState(s_raster);
        c->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        c->OMSetDepthStencilState(s_depthOn, 0);
        c->IASetInputLayout(s_layout);
        c->IASetVertexBuffers(0, 1, &s_vertices, &stride, &offset);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(s_vs, nullptr, 0);
        c->PSSetShader(s_ps, nullptr, 0);
        c->PSSetSamplers(0, 1, &s_nearest);
        srvs[0] = reinterpret_cast<ID3D11ShaderResourceView*>(static_cast<intptr_t>(texture));
        c->PSSetShaderResources(0, 1, srvs);
        c->Draw(static_cast<UINT>(v.size()), 0);

        c->OMSetRenderTargets(1, &t.imageRtv, nullptr);
        c->OMSetDepthStencilState(s_depthOff, 0);
        c->IASetInputLayout(nullptr);
        c->VSSetShader(s_vsFull, nullptr, 0);
        c->PSSetShader(s_psResolve, nullptr, 0);
        c->PSSetShaderResources(1, 1, &t.colorSrv);
        c->Draw(3, 0);
        srvs[0] = nullptr;
        c->PSSetShaderResources(0, 2, srvs);
        return t.imageSrv;
    }

    // Degrees the walk animation turns a bone about x (the game's names for the player's limbs).
    float LimbSwing(const std::string& bone, float swing)
    {
        if (bone == "rightarm" || bone == "leftleg") return swing;
        if (bone == "leftarm" || bone == "rightleg") return -swing;
        return 0.f;
    }
}

namespace Doll
{
    void Init(ID3D11Device* device, ID3D11DeviceContext* context) { s_device = device, s_context = context; }

    void Release()
    {
        for (Target& t : s_targets) t.Release();
        SafeRelease(s_vs), SafeRelease(s_vsFull), SafeRelease(s_ps), SafeRelease(s_psResolve), SafeRelease(s_layout), SafeRelease(s_vertices);
        SafeRelease(s_nearest), SafeRelease(s_raster), SafeRelease(s_depthOn), SafeRelease(s_depthOff);
        s_vertexRoom = 0, s_failed = false, s_device = nullptr, s_context = nullptr;
    }

    void NewFrame() { s_used = 0; }

    void Draw(ImDrawList* dl, ImVec2 a, ImVec2 b, const Skin& skin, const Pose& pose, ImU32 overlay)
    {
        if (!skin.model || !skin.tex) return;
        const SkinModel& m = *skin.model;
        const Frame f = Layout(a, b, pose);
        const float fall = pose.fall * 90.f * kRad;
        // Keep the model centred, standing (feet at y 0, 32 tall) or lying on its side after the roll.
        const float fs = std::sin(fall), ox = -16.f * fs, oy = -16.f + 10.f * fs;
        auto toView = [&](V3 p) {
            p = RotZ(p, -fall);
            p.x += ox;
            p.y += oy + pose.hop + pose.lift;
            p.z -= pose.hop * 0.6f;
            return RotX(RotY(p, f.yaw), f.pitch);
        };

        // Shadow on the ground under the feet.
        {
            const V3 s = RotX(RotY({0, oy - 6.f * fs, 0}, f.yaw), f.pitch);
            const float r = (7.f + 9.f * fs) * f.scale;
            dl->AddEllipseFilled({f.c.x + s.x * f.scale, f.c.y - s.y * f.scale}, {r, r * std::sin(f.pitch) + 2.f},
                                 IM_COL32(0, 0, 0, std::clamp(int(70 - pose.hop * 12.f - pose.lift * 4.f), 15, 70)), 0.f, 32);
        }

        // Bones: own rotation and limb swing about the pivot, then the parents'.
        auto bend = [&](V3 p, int bone) {
            for (int depth = 0; bone >= 0 && depth < 32; bone = m.bones[bone].parent, ++depth)
            {
                const SkinModel::Bone& bn = m.bones[bone];
                const float rx = bn.rotation[0] + LimbSwing(bn.name, pose.swing);
                if (rx == 0.f && bn.rotation[1] == 0.f && bn.rotation[2] == 0.f) continue;
                p = {p.x - bn.pivot[0], p.y - bn.pivot[1], p.z - bn.pivot[2]};
                p = RotZ(RotY(RotX(p, rx * kRad), -bn.rotation[1] * kRad), -bn.rotation[2] * kRad); // see skinmodel.cpp Rotate
                p = {p.x + bn.pivot[0], p.y + bn.pivot[1], p.z + bn.pivot[2]};
            }
            return p;
        };

        const ImVec4 tint = ImGui::ColorConvertU32ToFloat4(overlay);
        std::vector<Vertex> vertices;
        std::vector<V3> views; // 6 per drawn quad
        vertices.reserve(m.quads.size() * 6);
        float reach = 1.f; // farthest corner from the centre of the view
        for (const SkinModel::Quad& q : m.quads)
        {
            V3 w[4], v[4];
            for (int k = 0; k < 4; ++k) w[k] = bend({q.p[k][0], q.p[k][1], q.p[k][2]}, q.bone), v[k] = toView(w[k]);
            // Normal from the diagonals; corners run clockwise seen from outside.
            auto normal = [](const V3* c) {
                const V3 d0 = {c[2].x - c[0].x, c[2].y - c[0].y, c[2].z - c[0].z}, d1 = {c[3].x - c[1].x, c[3].y - c[1].y, c[3].z - c[1].z};
                V3 n = {d1.y * d0.z - d1.z * d0.y, d1.z * d0.x - d1.x * d0.z, d1.x * d0.y - d1.y * d0.x};
                const float l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
                return l > 0.f ? V3{n.x / l, n.y / l, n.z / l} : V3{0, 0, 1};
            };
            if (q.oneSided && normal(v).z <= 0.f) continue;
            const V3 n = normal(w);
            // Fixed light per direction: front and top 1, back 0.86, sides 0.78, bottom 0.6.
            const float light = n.x * n.x * 0.78f + n.y * n.y * (n.y > 0.f ? 1.f : 0.6f) + n.z * n.z * (n.z > 0.f ? 1.f : 0.86f);
            for (int k : {0, 1, 2, 0, 2, 3})
            {
                reach = std::max({reach, std::fabs(v[k].x), std::fabs(v[k].y), std::fabs(v[k].z)});
                views.push_back(v[k]);
                vertices.push_back({{}, {q.uv[k][0], q.uv[k][1]}, light, {tint.x, tint.y, tint.z, tint.w}});
            }
        }
        reach = std::min(reach + 1.f, 96.f);
        for (size_t i = 0; i < views.size(); ++i)
            vertices[i].pos[0] = views[i].x / reach, vertices[i].pos[1] = views[i].y / reach, vertices[i].pos[2] = 0.5f - views[i].z / reach * 0.5f;

        // Twice the pixels it covers on screen; steps of 64 so a zooming preview doesn't make new textures all the time.
        const float half = reach * f.scale;
        const UINT px = std::clamp((static_cast<UINT>(half * 4.f * std::max(State::menuScale.load(), 1.f)) + 63) / 64 * 64, 64u, 2048u);
        if (ID3D11ShaderResourceView* image = Render(vertices, skin.tex, px))
            dl->AddImage(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(image)), {f.c.x - half, f.c.y - half}, {f.c.x + half, f.c.y + half});
    }

    Frame Layout(ImVec2 a, ImVec2 b, const Pose& pose)
    {
        const float size = std::min(b.x - a.x, b.y - a.y);
        return {{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f}, size * 0.62f / 32.f, pose.yaw * kRad, pose.pitch * kRad, -16.f, pose.lift};
    }

    ImVec2 Frame::Project(float x, float y, float z, float* viewZ) const
    {
        const V3 v = RotX(RotY({x, y + oy + lift, z}, yaw), pitch);
        if (viewZ) *viewZ = v.z;
        return {c.x + v.x * scale, c.y - v.y * scale};
    }

    // A plain skin in flat colors (head, hair, shirt, trousers, shoes) for when no texture is available.
    ImTextureID PlainSkin(bool slim)
    {
        static ImTextureID tex[2] = {};
        if (tex[slim]) return tex[slim];
        std::string px(64 * 64 * 4, char(0));
        auto fill = [&](int x0, int y0, int x1, int y1, ImU32 c) {
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) memcpy(&px[(size_t(y) * 64 + x) * 4], &c, 4);
        };
        const ImU32 skinTone = IM_COL32(196, 140, 106, 255), hair = slim ? IM_COL32(214, 120, 50, 255) : IM_COL32(64, 42, 28, 255);
        const ImU32 shirt = slim ? IM_COL32(110, 160, 90, 255) : IM_COL32(60, 160, 170, 255), pants = IM_COL32(60, 64, 150, 255),
                    shoes = IM_COL32(70, 70, 76, 255);
        fill(0, 0, 32, 16, skinTone);  // head
        fill(8, 0, 16, 8, hair);       // top
        fill(0, 8, 32, 10, hair);      // hairline around the head
        fill(24, 8, 32, 16, hair);     // back of the head
        fill(16, 16, 40, 32, shirt);   // body
        fill(40, 16, 56, 32, skinTone); // right arm
        fill(40, 16, 56, 23, shirt);    // sleeve
        fill(32, 48, 48, 64, skinTone); // left arm
        fill(32, 48, 48, 55, shirt);
        fill(0, 16, 16, 32, pants);    // right leg
        fill(0, 29, 16, 32, shoes);
        fill(16, 48, 32, 64, pants);   // left leg
        fill(16, 61, 32, 64, shoes);
        tex[slim] = Icons::FromPixels(slim ? "plain-skin-slim" : "plain-skin", reinterpret_cast<const uint8_t*>(px.data()), 64, 64);
        return tex[slim];
    }

    Skin PreviewSkin(int model)
    {
        static double s_read = -10.0;
        static std::string s_key;
        static Skin s_own;
        Skin out;
        if (model == 0)
        {
            const double now = ImGui::GetTime();
            if (now - s_read > 1.0 || now < s_read)
            {
                s_read = now;
                uintptr_t impl = Game::LocalSkin();
#ifdef CLAWZ_DEV
                if (debugSkin >= 0)
                {
                    static std::vector<Game::ListedPlayer> list(512);
                    if (const int n = Game::PlayerList(list.data(), 512)) impl = list[debugSkin % n].skinImpl;
                }
#endif
                const std::string key = Game::SkinKey(impl);
                Game::SkinImage image;
                if (key.empty()) s_key.clear(), s_own = {};
                else if (key != s_key && Game::ReadSkin(impl, image))
                {
                    s_key = key;
                    s_own.tex = Icons::FromPixels("player-skin", reinterpret_cast<const uint8_t*>(image.rgba.data()), image.width, image.height);
                    s_own.model = image.model, s_own.own = true;
                    Log("skin: %ux%u, geometry '%s' (%s), %zu bones, %zu quads", image.width, image.height, image.geometry.c_str(),
                        image.custom ? "own model" : "standard", image.model->bones.size(), image.model->quads.size());
                }
            }
            if (s_own.tex) return s_own;
        }
        const bool slim = model == 2;
        out.model = SkinModel::Classic(slim, false);
        out.tex = Icons::Texture(slim ? "vanilla/textures/entity/alex" : "vanilla/textures/entity/steve");
        if (!out.tex) out.tex = PlainSkin(slim);
        return out;
    }
}
