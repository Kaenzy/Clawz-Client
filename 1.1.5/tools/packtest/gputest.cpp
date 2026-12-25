// packtest -gpu: runs PackRuntime on a synthetic frame (sky gradient over a flat ground plane with matching
// depth) through a hidden window's swap chain and saves the result as a BMP.
// PACK_GEOMETRY=1 adds terrain and water. PACK_ARM=1 adds a two-tone empty hand, PACK_HELD=1
// exercises its item path. PACK_BENCH=N measures N GPU frames with readback probes off.
// PACK_FAR_WATER=1 includes opaque water. PACK_DENSE=1 uses four times the terrain
// geometry and distinct buffers. PACK_ICE=1 tests ice in the solid layer.
#include "packruntime.h"
#include "chunkcapture.h"
#include "chunkmesh.h"
#include "blockids.h"
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

void Log(const char* fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
    printf("\n");
}

namespace
{
    using Microsoft::WRL::ComPtr;
    std::vector<ChunkCapture::Draw> chunks;
    uint64_t frameNo = 0;
    std::vector<ChunkCapture::ForwardDraw> weather;
    ComPtr<ID3D11VertexShader> weatherVs;
    ComPtr<ID3D11PixelShader> weatherPs;
    ComPtr<ID3D11ShaderResourceView> weatherAtlas;
    ComPtr<ID3D11BlendState> splashBlend;
    // Exercise the same weather and particle routing as the game. Fixed synthetic
    // streaks and splashes keep before/after screenshots deterministic.
    bool BuildRain(ID3D11Device* dev, ID3D11Buffer* ib)
    {
        const char* src = R"(
float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 || id == 2 ? 1 : -1, id >= 2 ? -1 : 1, 0.8, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    if ((p.x + p.y / 8) % 29 > 1 || (p.y + 13 * p.x) % 53 > 22) discard;
    return float4(.14, .23, .62, .55);
}
)";
        ComPtr<ID3DBlob> vs, ps;
        if (FAILED(D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs, nullptr)) ||
            FAILED(D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps, nullptr)) ||
            FAILED(dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &weatherVs)) ||
            FAILED(dev->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &weatherPs))) return false;
        D3D11_TEXTURE2D_DESC td{32, 32, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1,0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE};
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, &weatherAtlas))) return false;
        D3D11_BLEND_DESC blend{};
        blend.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
                                D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        if (FAILED(dev->CreateBlendState(&blend, &splashBlend))) return false;
        ChunkCapture::ForwardDraw d{};
        d.ib = ib, d.count = 6, d.vs = weatherVs.Get(), d.ps = weatherPs.Get(), d.blend = splashBlend.Get();
        d.psSrv[0] = weatherAtlas.Get();
        weather.push_back(d);
        d.psSrv[0] = nullptr;
        weather.push_back(d);
        return true;
    }
    std::vector<ChunkCapture::EntityDraw> parts;
    ComPtr<ID3D11Buffer> arm;
    ComPtr<ID3D11ShaderResourceView> handDepth;
    ComPtr<ID3D11Buffer> terrain, water, indices;
    std::vector<ComPtr<ID3D11Buffer>> terrainMeshes;
    ComPtr<ID3D11ShaderResourceView> atlas, entityDepth;
    ID3D11ShaderResourceView* preDepth = nullptr;

    // PACK_GEOMETRY=1 reproduces the extra off-camera captures needed by the shadow pass.
    // Tile one mesh over a 32 x 32 grid with a strip of water in front of the camera.
    bool BuildScene(ID3D11Device* dev, ID3D11ShaderResourceView* depth, D3D11_TEXTURE2D_DESC dd)
    {
        using DirectX::PackedVector::XMConvertFloatToHalf;
        struct Vertex { uint16_t x, y, z, w, block, sky; uint32_t color; uint16_t u, v; };
        static_assert(sizeof(Vertex) == 20);
        std::vector<Vertex> vertices;
        std::vector<uint16_t> order;
        const bool dense = getenv("PACK_DENSE") != nullptr;
        const int side = dense ? 32 : 16;
        const float scale = 16.f / side;
        for (int z = 0; z < side; ++z)
            for (int x = 0; x < side; ++x)
            {
                for (int i : {1, 2, 0, 0, 2, 3}) order.push_back((uint16_t)(vertices.size() + i));
                for (int i = 0; i < 4; ++i)
                {
                    int dx = i >= 2, dz = i == 1 || i == 2;
                    vertices.push_back({XMConvertFloatToHalf((x+dx)*scale), 0, XMConvertFloatToHalf((z+dz)*scale),
                        0x3c00, 0, 61439, 0xffffffff, (uint16_t)(512+dx*31744), (uint16_t)(512+dz*64512)});
                }
            }
        auto buffer = [&](auto& data, UINT bind, ID3D11Buffer** out) {
            D3D11_BUFFER_DESC desc{UINT(data.size() * sizeof(data[0])), D3D11_USAGE_DEFAULT, bind};
            D3D11_SUBRESOURCE_DATA init{data.data()};
            return SUCCEEDED(dev->CreateBuffer(&desc, &init, out));
        };
        if (!buffer(order, D3D11_BIND_INDEX_BUFFER, &indices) || !buffer(vertices, D3D11_BIND_VERTEX_BUFFER, &terrain)) return false;
        if (dense)
        {
            terrainMeshes.resize(32 * 32);
            for (auto& mesh : terrainMeshes)
                if (!buffer(vertices, D3D11_BIND_VERTEX_BUFFER, &mesh)) return false;
        }
        for (auto& vertex : vertices) vertex.u += 32768;
        if (!buffer(vertices, D3D11_BIND_VERTEX_BUFFER, &water)) return false;
        auto texture = [&](const void* data, ID3D11ShaderResourceView** out) {
            ComPtr<ID3D11Texture2D> tex;
            D3D11_SUBRESOURCE_DATA init{data, dd.Width * 4};
            return SUCCEEDED(dev->CreateTexture2D(&dd, &init, &tex)) && SUCCEEDED(dev->CreateShaderResourceView(tex.Get(), nullptr, out));
        };
        if (!texture(std::vector<float>(dd.Width * dd.Height, 1.f).data(), &entityDepth)) return false;
        preDepth = depth;
        dd.Width = 32, dd.Height = 16, dd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        std::vector<uint32_t> pixels(512);
        for (int i = 0; i < 512; ++i)
            pixels[i] = (i & 16) ? 0xb0fd8271 : ((i ^ (i >> 5)) & 1) ? 0xff45814a : 0xff427744;
        if (!texture(pixels.data(), &atlas)) return false;
        const bool farWater = getenv("PACK_FAR_WATER") != nullptr;
        for (int layer = 0; layer < 2; ++layer)
            for (int z = -16; z < 16; ++z)
                for (int x = -16; x < 16; ++x)
                {
                    if (layer && (x < -2 || x >= 2)) continue;
                    ChunkCapture::Draw d{};
                    d.vb = layer || (farWater && z < -8 && x >= -4 && x < 4) ? water.Get() : terrain.Get();
                    if (dense && d.vb == terrain.Get()) d.vb = terrainMeshes[chunks.size()].Get();
                    d.ib = indices.Get(), d.count = (UINT)order.size(), d.atlas = atlas.Get();
                    d.origin[0] = x * 16.f, d.origin[1] = layer ? -1.5f : -2.f, d.origin[2] = z * 16.f, d.origin[3] = 1.f;
                    d.translucent = d.water = layer != 0;
                    d.distant = !layer && d.vb == water.Get(); // the game draws its far water with the opaque chunks
                    chunks.push_back(d);
                }
        printf("synthetic scene: %zu chunk draws\n", chunks.size());
        return true;
    }

    // The game has already drawn the skin and sleeve into the scene. Deliberately give
    // the replay a different texture so a lost native skin is unambiguous in the probe.
    bool BuildArm(ID3D11Device* dev, std::vector<uint32_t>& color, D3D11_TEXTURE2D_DESC dd, const PackRuntime::Frame& fr)
    {
        using DirectX::PackedVector::XMConvertFloatToHalf;
        struct Vertex { uint16_t x, y, z, w; uint32_t normal; uint16_t u, v; };
        Vertex quad[4]{};
        for (int i = 0; i < 4; ++i)
        {
            const float x = i >= 2 ? 0.6f : 0.2f, y = (i == 1 || i == 2) ? -0.2f : -0.8f;
            quad[i] = {XMConvertFloatToHalf(x / fr.proj[0]), XMConvertFloatToHalf(y / fr.proj[5]),
                       0xbc00, 0x3c00, 0x007f0000, 16384, 32768};
        }
        D3D11_BUFFER_DESC desc{sizeof quad, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER};
        D3D11_SUBRESOURCE_DATA init{quad};
        if (FAILED(dev->CreateBuffer(&desc, &init, &arm))) return false;
        ChunkCapture::EntityDraw d{};
        d.pass = ChunkCapture::kEntityHand, d.vb = arm.Get(), d.ib = indices.Get(), d.count = 6, d.tex = atlas.Get();
        memcpy(d.proj, fr.proj, sizeof d.proj);
        memcpy(d.worldView, fr.view, sizeof d.worldView);
        d.light[0] = d.light[1] = d.light[2] = 1.f;
        parts.push_back(d);
        std::vector<float> z(dd.Width * dd.Height, 1.f);
        for (UINT y = dd.Height * 6 / 10; y < dd.Height * 9 / 10; ++y)
            for (UINT x = dd.Width * 6 / 10; x < dd.Width * 8 / 10; ++x)
            {
                z[y * dd.Width + x] = -fr.proj[10] + fr.proj[14];
                color[y * dd.Width + x] = x < dd.Width * 7 / 10 ? 0xffd03030 : 0xff3040d0;
            }
        ComPtr<ID3D11Texture2D> tex;
        init = {z.data(), dd.Width * 4};
        return SUCCEEDED(dev->CreateTexture2D(&dd, &init, &tex)) && SUCCEEDED(dev->CreateShaderResourceView(tex.Get(), nullptr, &handDepth));
    }

    // Populate real 4x multisample inputs once, outside the timer. Offset two samples
    // at silhouettes so coverage and nearest-depth selection are exercised as well.
    bool Multisample(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::vector<uint32_t>& color,
                     D3D11_TEXTURE2D_DESC& dd, ID3D11ShaderResourceView* depth,
                     ComPtr<ID3D11ShaderResourceView>& msColor, ComPtr<ID3D11ShaderResourceView>& msDepth)
    {
        const char* source = R"(
Texture2D<float4> color : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float> hand : register(t2);
float4 vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
void ps(float4 pos : SV_Position, uint k : SV_SampleIndex, out float4 c : SV_Target0,
        out float z : SV_Target1, out float arm : SV_Target2)
{
    int3 p = int3(max(int2(pos.xy) - int2(k == 1, k == 2), 0), 0);
    c = color.Load(p);
    z = depth.Load(p);
    arm = hand.Load(p);
}
)";
        ComPtr<ID3DBlob> vs, ps;
        ComPtr<ID3D11VertexShader> vertex;
        ComPtr<ID3D11PixelShader> pixel;
        if (FAILED(D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs, nullptr)) ||
            FAILED(D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps, nullptr)) ||
            FAILED(dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex)) ||
            FAILED(dev->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel))) return false;
        D3D11_TEXTURE2D_DESC d = dd;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        D3D11_SUBRESOURCE_DATA init{color.data(), d.Width * 4};
        ComPtr<ID3D11Texture2D> scene;
        ComPtr<ID3D11ShaderResourceView> sceneView, msHand;
        if (FAILED(dev->CreateTexture2D(&d, &init, &scene)) || FAILED(dev->CreateShaderResourceView(scene.Get(), nullptr, &sceneView))) return false;
        d.SampleDesc.Count = 4;
        d.BindFlags |= D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11RenderTargetView> targets[3];
        ID3D11ShaderResourceView** views[] = {msColor.GetAddressOf(), msDepth.GetAddressOf(), msHand.GetAddressOf()};
        for (int i = 0; i < 3; ++i)
        {
            if (i) d.Format = DXGI_FORMAT_R32_FLOAT;
            ComPtr<ID3D11Texture2D> tex;
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &tex)) ||
                FAILED(dev->CreateRenderTargetView(tex.Get(), nullptr, &targets[i])) ||
                FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, views[i]))) return false;
        }
        ID3D11RenderTargetView* rts[] = {targets[0].Get(), targets[1].Get(), targets[2].Get()};
        ID3D11ShaderResourceView* in[] = {sceneView.Get(), depth, handDepth.Get()};
        D3D11_VIEWPORT viewport{0, 0, float(d.Width), float(d.Height), 0, 1};
        ctx->RSSetViewports(1, &viewport);
        ctx->OMSetRenderTargets(3, rts, nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vertex.Get(), nullptr, 0);
        ctx->PSSetShader(pixel.Get(), nullptr, 0);
        ctx->PSSetShaderResources(0, 3, in);
        ctx->Draw(3, 0);
        ctx->ClearState();
        if (handDepth) handDepth = msHand;
        if (preDepth) preDepth = msDepth.Get();
        dd = d;
        return true;
    }

    bool SaveBmp(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, const std::wstring& path)
    {
        D3D11_TEXTURE2D_DESC d;
        tex->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ, d.MiscFlags = 0;
        ID3D11Texture2D* st = nullptr;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &st))) return false;
        ctx->CopyResource(st, tex);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) return st->Release(), false;
        BITMAPFILEHEADER fh{};
        BITMAPINFOHEADER ih{};
        ih.biSize = sizeof ih, ih.biWidth = (LONG)d.Width, ih.biHeight = -(LONG)d.Height, ih.biPlanes = 1, ih.biBitCount = 32;
        fh.bfType = 0x4D42, fh.bfOffBits = sizeof fh + sizeof ih, fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
        std::ofstream f(path, std::ios::binary);
        f.write((char*)&fh, sizeof fh).write((char*)&ih, sizeof ih);
        for (UINT y = 0; y < d.Height; ++y) f.write((char*)m.pData + y * m.RowPitch, d.Width * 4);
        ctx->Unmap(st, 0);
        st->Release();
        return true;
    }
}

int GpuTest(const std::wstring& pack, const std::wstring& out, int worldTime, int passes, int view)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool geometry = getenv("PACK_GEOMETRY") != nullptr;
    const char* benchArg = getenv("PACK_BENCH");
    const int bench = benchArg ? std::clamp(atoi(benchArg), 0, 1000) : 0;
    const UINT W = geometry ? 1920 : 1280, H = geometry ? 1000 : 720;
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW, wc.hInstance = GetModuleHandleW(nullptr), wc.lpszClassName = L"packtest";
    RegisterClassW(&wc);
    HWND wnd = CreateWindowW(L"packtest", L"packtest", WS_OVERLAPPEDWINDOW, 0, 0, W, H, nullptr, nullptr, wc.hInstance, nullptr);
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferDesc.Width = W, sd.BufferDesc.Height = H, sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1, sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, sd.BufferCount = 2, sd.OutputWindow = wnd, sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    IDXGISwapChain* swap = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    // The pack's shadow vertex shader writes UAVs, which requires feature level 11.1.
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &swap, &dev, nullptr, &ctx)))
    {
        printf("no D3D11 device\n");
        return 1;
    }

    // Camera: eye 2 blocks above a ground plane, looking along -Z, 70 deg vertical FOV.
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapterDesc{};
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
        SUCCEEDED(adapter->GetDesc(&adapterDesc))) printf("GPU: %ls, feature level 0x%x\n", adapterDesc.Description, dev->GetFeatureLevel());
    const float n = 0.1f, f = 512.f, fov = 70.f * 3.14159265f / 180.f, aspect = (float)W / H;
    const float ys = 1.f / std::tan(fov / 2), xs = ys / aspect;
    PackRuntime::Frame fr{};
    float proj[16] = {xs, 0, 0, 0, 0, ys, 0, 0, 0, 0, f / (n - f), -1, 0, 0, n * f / (n - f), 0};
    memcpy(fr.proj, proj, sizeof proj);
    for (int i = 0; i < 16; ++i) fr.view[i] = i % 5 == 0 ? 1.f : 0.f;
    fr.viewPos[0] = 0.5, fr.viewPos[1] = 64, fr.viewPos[2] = 0.5;
    fr.worldTime = worldTime;
    if (geometry) fr.renderDistance = 256.f;

    // Scene + depth (D3D orientation: row 0 = top).
    std::vector<uint32_t> color(W * H);
    std::vector<float> depth(W * H);
    const float a = f / (f - n), b = -n * f / (f - n);
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x)
        {
            const float nx = (x + 0.5f) / W * 2 - 1, ny = 1 - (y + 0.5f) / H * 2;
            const float dy = ny / ys;
            float d = 1.f;
            uint32_t c;
            if (dy < -1e-4f)
            {
                const float t = 2.f / -dy; // distance along -Z to the plane y = -2
                d = t < f ? a + b / t : 1.f;
                const float wx = nx / xs * t, wz = t;
                const bool check = ((int)std::floor(wx) + (int)std::floor(wz)) & 1;
                const int g = check ? 0x6A : 0x5C;
                c = 0xFF000000 | (0x2E << 16) | (g << 8) | 0x3A;
            }
            else
            {
                const float k = std::min(1.f, dy * 2);
                const int r = (int)(170 - 90 * k), g = (int)(200 - 70 * k), bl = 255;
                c = 0xFF000000 | (r << 16) | (g << 8) | bl;
            }
            color[y * W + x] = c;
            depth[y * W + x] = d;
        }
    ID3D11Texture2D* back = nullptr;
    swap->GetBuffer(0, IID_PPV_ARGS(&back));
    D3D11_TEXTURE2D_DESC dd{};
    dd.Width = W, dd.Height = H, dd.MipLevels = 1, dd.ArraySize = 1, dd.Format = DXGI_FORMAT_R32_FLOAT, dd.SampleDesc.Count = 1;
    dd.Usage = D3D11_USAGE_DEFAULT, dd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{depth.data(), W * 4, 0};
    ID3D11Texture2D* depthTex = nullptr;
    ID3D11ShaderResourceView* depthSrv = nullptr;
    if (FAILED(dev->CreateTexture2D(&dd, &init, &depthTex)) || FAILED(dev->CreateShaderResourceView(depthTex, nullptr, &depthSrv))) return 1;
    if (geometry && !BuildScene(dev, depthSrv, dd)) return 1;
    if (const char* rain = getenv("PACK_RAIN"))
    {
        fr.rain = std::clamp(float(atof(rain)), 0.f, 1.f);
        if (geometry && fr.rain > 0 && !BuildRain(dev, indices.Get())) return 1;
    }
    if (geometry && getenv("PACK_ARM") && !BuildArm(dev, color, dd, fr)) return 1;
    if (getenv("PACK_HELD")) strcpy_s(fr.heldItem, "stick");
    ComPtr<ID3D11ShaderResourceView> msColor, msDepth;
    if (getenv("PACK_MSAA") && !Multisample(dev, ctx, color, dd, depthSrv, msColor, msDepth)) return 1;
    ComPtr<ID3D11Query> fence;
    D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
    if (bench && FAILED(dev->CreateQuery(&query, &fence))) return 1;
    if (bench) printf("Fixed simulation at 60 FPS. Compare measured pack GPU milliseconds.\n");

    wchar_t cache[MAX_PATH];
    GetTempPathW(MAX_PATH, cache);
    wcscat_s(cache, L"packtest-cache");
    const DWORD t0 = GetTickCount();
    std::map<std::string, std::string> overrides; // PACK_OPTIONS="SHADOW_QUALITY=-1;BLOOM=false"
    if (const char* env = getenv("PACK_OPTIONS"))
    {
        std::string all = env, item;
        for (size_t i = 0; i <= all.size(); ++i)
            if (i == all.size() || all[i] == ';')
            {
                if (size_t eq = item.find('='); eq != std::string::npos) overrides[item.substr(0, eq)] = item.substr(eq + 1);
                item.clear();
            }
            else item += all[i];
    }
    const char* profile = getenv("PACK_PROFILE");
    auto load = [&] { PackRuntime::Load(pack, cache, profile ? profile : "", overrides); };
    if (getenv("PACK_RELOAD"))
    {
        load();
        Sleep(120);
        const DWORD start = GetTickCount();
        PackRuntime::Deactivate();
        if (PackRuntime::GetStatus() != PackRuntime::Status::Off) { PackRuntime::Unload(); return 1; }
        PackRuntime::Load(pack + L".missing", cache, "", {});
        load();
        printf("cancel + replace: %lu ms\n", GetTickCount() - start);
    }
    load();
    PackRuntime::Debug(passes, view);
    if (!bench && handDepth) PackRuntime::DebugProbe({{1248, 249}, {1440, 249}});
    else if (!bench) PackRuntime::DebugProbe({{640, 620}, {640, 330}, {640, 200}, {640, 40}});
    std::string text, last;
    int frames = 0;
    ComPtr<ID3D11Query> stats;
    D3D11_QUERY_DESC statsDesc{D3D11_QUERY_PIPELINE_STATISTICS, 0};
    if (bench && FAILED(dev->CreateQuery(&statsDesc, &stats))) return 1;
    const int target = bench ? 24 + bench : 8;
    for (int i = 0; i < 6000 && frames < target; ++i)
    {
        ctx->UpdateSubresource(back, 0, nullptr, color.data(), W * 4, 0);
        fr.frameTime = 1.f / 60, ++frameNo;
        if (stats && frames == 14) ctx->Begin(stats.Get());
        const bool drew = PackRuntime::Apply(dev, ctx, swap, msDepth ? msDepth.Get() : depthSrv, handDepth.Get(), dd, fr, msColor.Get());
        if (stats && frames == 14) ctx->End(stats.Get());
        const auto st = PackRuntime::GetStatus(&text);
        if (text != last) printf("[%5lu ms] %s\n", GetTickCount() - t0, (last = text).c_str());
        if (st == PackRuntime::Status::Failed) break;
        if (drew)
        {
            if (++frames == 16 && bench) PackRuntime::DebugPerf(bench);
            // Compare cached reactivation with a full program reload at the same
            // frame. Both restart temporal buffers, unlike uninterrupted playback.
            if (frames == 4 && (getenv("PACK_TOGGLE") || getenv("PACK_COLD_TOGGLE")))
            {
                const DWORD start = GetTickCount();
                const bool cold = getenv("PACK_COLD_TOGGLE") != nullptr;
                if (cold) PackRuntime::Unload();
                else PackRuntime::Deactivate();
                load();
                if (!cold && PackRuntime::GetStatus() != PackRuntime::Status::Ready)
                {
                    PackRuntime::Unload();
                    PackRuntime::Release();
                    return 1;
                }
                if (!cold) printf("cached ZIP reactivation: %lu ms (programs only)\n", GetTickCount() - start);
            }
            // No Present in the hidden test. Bound the queue so the four-frame timer
            // ring gets its results back. The fence is outside the measured interval.
            if (bench && !(frames % 3))
            {
                ctx->End(fence.Get());
                ctx->Flush();
                const DWORD start = GetTickCount();
                HRESULT hr;
                while ((hr = ctx->GetData(fence.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE &&
                       GetTickCount() - start < 10000) SwitchToThread();
                if (hr != S_OK) break;
                if (frames == 15)
                {
                    D3D11_QUERY_DATA_PIPELINE_STATISTICS data{};
                    if (ctx->GetData(stats.Get(), &data, sizeof data, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
                    printf("pipeline: %llu primitives, %llu VS invocations, %llu PS invocations\n",
                           data.IAPrimitives, data.VSInvocations, data.PSInvocations);
                }
            }
        }
        else Sleep(50);
    }
    if (frames != target) { printf("incomplete render\n"); PackRuntime::Unload(); PackRuntime::Release(); return 1; }
    if (getenv("PACK_DESCRIBE")) printf("%s", PackRuntime::Describe().c_str());
    const auto probes = PackRuntime::DebugProbeValues();
    for (const auto& v : probes) printf("probe %9.4f %9.4f %9.4f %9.4f\n", v[0], v[1], v[2], v[3]);
    printf("drew %d frames, saving %ls\n", frames, out.c_str());
    bool saved = SaveBmp(dev, ctx, back, out);
    PackRuntime::Unload();
    PackRuntime::Release();
    if (!bench && handDepth && !fr.heldItem[0] && passes < 0 && view == -1 &&
        (probes.size() != 2 || probes[0][0] <= probes[0][2] || probes[1][2] <= probes[1][0]))
    {
        printf("lost native arm colours\n");
        return 1;
    }
    return saved ? 0 : 1;
}

// Inject the optional synthetic geometry into the same renderer as the game.
namespace ChunkCapture
{
    void SetWanted(bool) {}
    uint64_t Frame() { return frameNo; }
    const std::vector<Draw>& Draws() { return chunks; }
    const std::vector<Draw>& Nearby(float) { return Draws(); }
    ID3D11ShaderResourceView* PreTranslucentDepth() { return preDepth; }
    ID3D11ShaderResourceView* PreTranslucentColor() { return nullptr; }
    ID3D11ShaderResourceView* EntityDepth() { return entityDepth.Get(); }
    bool OwnsDepthView(ID3D11DepthStencilView*) { return false; }
    const std::vector<EntityDraw>& EntityDraws() { return parts; }
    const std::vector<ForwardDraw>& ForwardDraws() { return weather; }
    void SetWantForward(bool) {}
    void SetWantPlayerShadow(bool) {}
}
#include "game.h"
namespace Game
{
    uint32_t ShaderConstantOffset(const char*, const char*) { return UINT32_MAX; } // no game: entity bakes are never set up
}
namespace BlockIds
{
    std::vector<Rect> AtlasRects(const std::map<std::string, int>& ids, int* named)
    {
        if (getenv("PACK_ICE") && ids.count("ice"))
        {
            if (named) *named = 1;
            return {{0.f, 0.f, 0.5f, 1.f, ids.at("ice")}};
        }
        if (named) *named = 0;
        return {};
    }
}
