// The game on its D3D11 fallback renderer, as a stand-in (see hosttest.cpp, same commands): the world and a UI on the back buffer.
// It sets shaders, states and the viewport once and never again: what the client leaves behind on the context shows in the picture.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")

static float g_yaw, g_pos[3] = {0.f, 1.62f, 0.f}, g_view[16], g_proj[16];
static unsigned g_frame;
static FILE* g_log;
extern "C" __declspec(dllexport) void HostCamera(float* view, float* proj, float* pos, unsigned* frame)
{
    memcpy(view, g_view, 64), memcpy(proj, g_proj, 64), memcpy(pos, g_pos, 12), *frame = g_frame;
}
extern "C" __declspec(dllexport) int HostActor(float*) { return 0; } // no players in this world
static void Check(HRESULT hr, int line, const char* what)
{
    if (FAILED(hr)) fprintf(g_log, "FAILED %08lX line %d: %s\n", hr, line, what), fflush(g_log), ExitProcess(2);
}
#define CHECK(...) Check((__VA_ARGS__), __LINE__, #__VA_ARGS__)

static const char* kShader = R"(
cbuffer C : register(b0) { float4 right, up, fwd, pos, proj; float4 rect, color; } // proj: x scale, y scale, a, b
struct V { float4 p : SV_Position; float2 uv : TEXCOORD; };
V vs(uint i : SV_VertexID) { V o; o.uv = float2(i & 1, i >> 1); float2 c = lerp(rect.xy, rect.zw, o.uv); o.p = float4(c.x * 2 - 1, 1 - c.y * 2, 0, 1); return o; }
Texture2D tex : register(t0);
float4 blit(V v) : SV_Target { return float4(tex.Load(int3(v.p.xy, 0)).rgb, 1); }
float4 ui(V v) : SV_Target { return color; }
float4 layer(V v) : SV_Target { return tex.Load(int3(v.p.xy, 0)); }
struct O { float4 c : SV_Target; float d : SV_Depth; };
O hand(V v) { O o; o.c = float4(frac(v.p.x / 16) < .5 ? float3(.3, .9, .9) : float3(.02, .1, .5), 1); o.d = .5; return o; } // the player's stripes
O world(V v) { // red <= green everywhere, so red on the image can only be UI
    float2 n = float2(v.uv.x * 2 - 1, 1 - v.uv.y * 2) / proj.xy;
    float3 r = right.xyz * n.x + up.xyz * n.y + fwd.xyz; // length 1 along the view direction
    float t = 1e6; float3 c = lerp(float3(.45, .68, .95), float3(.2, .4, .8), saturate(v.uv.y * -1 + 1));
    if (r.y < -1e-4) { t = -pos.y / r.y; float2 g = pos.xz + r.xz * t; c = (((int)floor(g.x) + (int)floor(g.y)) & 1) ? float3(.2, .55, .2) : float3(.1, .32, .12); }
    for (int i = 0; i < 24; i++) { // pillars around the start
        float a = i * 0.2618, d = 4 + (i % 4) * 5; float2 q = float2(cos(a), sin(a)) * d - pos.xz;
        float A = dot(r.xz, r.xz), B = dot(q, r.xz), D = B * B - A * (dot(q, q) - .25);
        if (D > 0) { float h = (B - sqrt(D)) / A; float y = pos.y + r.y * h; if (h > 0.05 && h < t && y > 0 && y < 4) { t = h; c = (i & 1) ? float3(.8, .85, .8) : float3(.05, .1, .1); } }
    }
    O o; o.c = float4(c, 1); o.d = t > 9e5 ? 1 : saturate(proj.z + proj.w / t); return o;
})";

struct Constants { float right[4], up[4], fwd[4], pos[4], proj[4], rect[4], color[4]; };


static ID3D11Device* dev;
static ID3D11DeviceContext* ctx;
static ID3D11RenderTargetView* back;
static UINT W = 1920, H = 1009;
// The renderer's swap chain, the flags its resizes pass (a constant in the game) and its last size, for Unlock FPS.
static IDXGISwapChain1* swap;
static UINT g_swapFlags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH, g_lastWidth = W;
extern "C" __declspec(dllexport) void HostChain(void** to) { to[0] = &swap, to[1] = nullptr, to[2] = &g_swapFlags, to[3] = &g_lastWidth; }

// The context belongs to this thread: anybody else calling it is what hangs the real game.
static DWORD g_thread;
static void(STDMETHODCALLTYPE* oClearState)(ID3D11DeviceContext*);
static void(STDMETHODCALLTYPE* oFlush)(ID3D11DeviceContext*);
static void OwnThread(ID3D11DeviceContext* c, const char* what)
{
    if (c == ctx && GetCurrentThreadId() != g_thread) fprintf(g_log, "FAILED: %s on the game's context from another thread\n", what), fflush(g_log);
}
static void STDMETHODCALLTYPE hkClearState(ID3D11DeviceContext* c) { OwnThread(c, "ClearState"), oClearState(c); }
static void STDMETHODCALLTYPE hkFlush(ID3D11DeviceContext* c) { OwnThread(c, "Flush"), oFlush(c); }
static void WatchThreads()
{
    g_thread = GetCurrentThreadId();
    void** const vt = *(void***)ctx;
    DWORD old;
    VirtualProtect(vt + 110, 16, PAGE_READWRITE, &old);
    oClearState = (decltype(oClearState))vt[110], oFlush = (decltype(oFlush))vt[111];
    vt[110] = (void*)hkClearState, vt[111] = (void*)hkFlush;
    VirtualProtect(vt + 110, 16, old, &old);
}

// The frame as the game draws it (recorded in 1.26.71): HUD into an image of its own; world into another one, its depth cleared,
// the hand; world and then HUD drawn on a multisampled image, which is resolved. Mode merged: the world is drawn on that one itself;
// cross: also the crosshair, before the HUD (recorded in 1.26.51).
struct Target { ID3D11Texture2D* tex; ID3D11RenderTargetView* rtv; ID3D11ShaderResourceView* srv; ID3D11Texture2D* depth; ID3D11DepthStencilView* dsv; };
static Target g_hudT, g_worldT, g_mainT;
template <class T> static void Drop(T*& p) { if (p) p->Release(); p = nullptr; }
static void Make(Target& t, UINT samples)
{
    Drop(t.tex), Drop(t.rtv), Drop(t.srv), Drop(t.depth), Drop(t.dsv);
    D3D11_TEXTURE2D_DESC d = {W, H, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {samples, 0}, D3D11_USAGE_DEFAULT, UINT(D3D11_BIND_RENDER_TARGET | (samples > 1 ? 0 : D3D11_BIND_SHADER_RESOURCE))};
    CHECK(dev->CreateTexture2D(&d, nullptr, &t.tex));
    CHECK(dev->CreateRenderTargetView(t.tex, nullptr, &t.rtv));
    if (samples == 1) CHECK(dev->CreateShaderResourceView(t.tex, nullptr, &t.srv));
    d.Format = samples > 1 ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_R24G8_TYPELESS, d.BindFlags = D3D11_BIND_DEPTH_STENCIL | (samples > 1 ? 0 : D3D11_BIND_SHADER_RESOURCE);
    CHECK(dev->CreateTexture2D(&d, nullptr, &t.depth));
    const D3D11_DEPTH_STENCIL_VIEW_DESC v = {DXGI_FORMAT_D24_UNORM_S8_UINT, samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D};
    CHECK(dev->CreateDepthStencilView(t.depth, &v, &t.dsv));
}

static void CreateTarget(IDXGISwapChain1* swap)
{
    ID3D11Texture2D* t = nullptr;
    CHECK(swap->GetBuffer(0, IID_PPV_ARGS(&t)));
    CHECK(dev->CreateRenderTargetView(t, nullptr, &back));
    Make(g_hudT, 1), Make(g_worldT, 1), Make(g_mainT, 8);
    t->Release();
    const D3D11_VIEWPORT vp = {0, 0, float(W), float(H), 0, 1};
    ctx->RSSetViewports(1, &vp);
}

int wmain(int argc, wchar_t** argv) // <client dll> <game version>
{
    if (argc < 3) return 1;
    wchar_t base[MAX_PATH];
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    const std::wstring dir = std::wstring(base) + L"\\Clawz\\" + argv[2] + L"\\", cmdFile = dir + L"host.cmd";
    CreateDirectoryW((std::wstring(base) + L"\\Clawz").c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    _wfopen_s(&g_log, (dir + L"host.log").c_str(), L"w");
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW, wc.hInstance = GetModuleHandleW(nullptr), wc.lpszClassName = L"ClawzHost";
    RegisterClassW(&wc);
    HWND wnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"ClawzHost", L"Clawz test host", WS_POPUP, -20000, -20000, W, H, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(wnd, SW_SHOWNOACTIVATE);

    IDXGIFactory2* factory = nullptr;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    CHECK(D3D11CreateDevice(nullptr, GetEnvironmentVariableW(L"CLAWZ_WARP", nullptr, 0) ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, // WARP: new D3D11 code can't hang the graphics card there
                            nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx));
    DXGI_SWAP_CHAIN_DESC1 sd = {W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 3, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, DXGI_ALPHA_MODE_UNSPECIFIED, g_swapFlags};
    IDXGISwapChain1* second = nullptr;
    CHECK(factory->CreateSwapChainForHwnd(dev, wnd, &sd, nullptr, nullptr, &swap));
    CreateTarget(swap);
    WatchThreads();

    auto shader = [&](const char* entry, const char* target) {
        ID3DBlob *b = nullptr, *e = nullptr;
        CHECK(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, entry, target, 0, 0, &b, &e));
        return b;
    };
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader *world = nullptr, *ui = nullptr, *hand = nullptr, *blit = nullptr, *layer = nullptr;
    ID3DBlob* b = shader("vs", "vs_5_0");
    CHECK(dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs));
    b = shader("world", "ps_5_0");
    CHECK(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &world));
    b = shader("ui", "ps_5_0");
    CHECK(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &ui));
    b = shader("hand", "ps_5_0");
    CHECK(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &hand));
    b = shader("blit", "ps_5_0");
    CHECK(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &blit));
    b = shader("layer", "ps_5_0");
    CHECK(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &layer));
    const D3D11_BUFFER_DESC bd = {sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    ID3D11Buffer* cb = nullptr;
    CHECK(dev->CreateBuffer(&bd, nullptr, &cb));
    D3D11_BLEND_DESC bl = {};
    bl.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    ID3D11BlendState* blend = nullptr;
    CHECK(dev->CreateBlendState(&bl, &blend));
    ID3D11BlendState* over = nullptr; // for an image that has its alpha in its colours already
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    CHECK(dev->CreateBlendState(&bl, &over));
    ID3D11BlendState* invert = nullptr; // the game's crosshair
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_INV_DEST_COLOR, bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_COLOR;
    CHECK(dev->CreateBlendState(&bl, &invert));
    D3D11_DEPTH_STENCIL_DESC ds = {TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS_EQUAL};
    ID3D11DepthStencilState* depth = nullptr;
    CHECK(dev->CreateDepthStencilState(&ds, &depth));
    ID3D11DepthStencilState* flat = nullptr;
    ds.DepthEnable = FALSE;
    CHECK(dev->CreateDepthStencilState(&ds, &flat));
    const D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE};
    ID3D11RasterizerState* raster = nullptr;
    CHECK(dev->CreateRasterizerState(&rd, &raster));
    // Once, never again.
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(vs, nullptr, 0), ctx->VSSetConstantBuffers(0, 1, &cb), ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->RSSetState(raster), ctx->OMSetBlendState(blend, nullptr, UINT_MAX), ctx->OMSetDepthStencilState(depth, 0);

    HMODULE client = LoadLibraryW(argv[1]);
    fprintf(g_log, "client %p, error %lu\n", client, client ? 0 : GetLastError()), fflush(g_log);
    if (!client) return 3;

    std::string mode = "ui";
    float yawRate = 90.f, forward = 0.f;
    LARGE_INTEGER freq, last, now;
    QueryPerformanceFrequency(&freq), QueryPerformanceCounter(&last);
    for (;;)
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) TranslateMessage(&msg), DispatchMessageW(&msg);
        if (g_frame % 6 == 0)
        {
            FILE* f = nullptr;
            char m[32] = "";
            if (!_wfopen_s(&f, cmdFile.c_str(), L"r") && f)
            {
                fscanf_s(f, "%31s %f %f", m, 32u, &yawRate, &forward), fclose(f), DeleteFileW(cmdFile.c_str());
                if (m[0]) mode = m;
            }
        }
        if (mode == "quit") break;
        if (mode == "window")
        {
            HWND other = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"ClawzHost", L"second", WS_POPUP, -20000, -10000, 400, 300, nullptr, nullptr, wc.hInstance, nullptr);
            ShowWindow(other, SW_SHOWNOACTIVATE);
            DXGI_SWAP_CHAIN_DESC1 d = sd;
            d.Width = 400, d.Height = 300;
            CHECK(factory->CreateSwapChainForHwnd(dev, other, &d, nullptr, nullptr, &second));
            mode = "ui", yawRate = forward = 0.f;
        }
        if (g_lastWidth != W) mode = "size", yawRate = float(W), forward = float(H); // the client asked for a resize
        const bool chain = mode == "chain", size = mode == "size";
        if (mode == "resize" || mode == "picture" || size || chain)
        {
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            back->Release();
            if (mode == "resize") W = W == 1920 ? 1280 : 1920, H = H == 1009 ? 720 : 1009;
            else W = UINT(yawRate), H = UINT(forward), yawRate = forward = 0.f;
            if (size || chain) SetWindowPos(wnd, nullptr, 0, 0, W, H, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            if (chain)
            {
                swap->Release(); // the client must have let go of it when the next one is made
                ctx->Flush();
                sd.Width = W, sd.Height = H;
                CHECK(factory->CreateSwapChainForHwnd(dev, wnd, &sd, nullptr, nullptr, &swap));
            }
            else CHECK(swap->ResizeBuffers(3, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, g_swapFlags)); // fails when anybody still holds a buffer
            CreateTarget(swap);
            g_lastWidth = W;
            mode = "ui";
        }
        do Sleep(1), QueryPerformanceCounter(&now); while (double(now.QuadPart - last.QuadPart) / freq.QuadPart < 1.0 / 60.0);
        const float dt = min(float(double(now.QuadPart - last.QuadPart) / freq.QuadPart), 0.1f);
        last = now;

        // Camera: glm conventions, like the game's (column-major, looking down -z, depth 0..1).
        g_yaw += yawRate * dt * 0.0174533f;
        const float s = sinf(g_yaw), c = cosf(g_yaw), pitch = -0.12f, sp = sinf(pitch), cp = cosf(pitch);
        const float fwd[3] = {-s * cp, sp, c * cp}, right[3] = {-c, 0, -s}, up[3] = {s * sp, cp, -c * sp};
        // Back and forth: a jump to the start is a teleport for the client, and that frame rightly has no blur.
        static float way = 1.f;
        if (fabsf(g_pos[0]) + fabsf(g_pos[2]) > 30.f) way = -s * g_pos[0] + c * g_pos[2] > 0.f ? -1.f : 1.f;
        g_pos[0] += -s * forward * way * dt, g_pos[2] += c * forward * way * dt;
        const float ys = 1.f / tanf(70.f * 0.0087266f), xs = ys * H / W, n = 0.05f, f = 1000.f;
        memset(g_view, 0, 64), memset(g_proj, 0, 64);
        for (int i = 0; i < 3; i++) g_view[i * 4] = right[i], g_view[i * 4 + 1] = up[i], g_view[i * 4 + 2] = -fwd[i];
        g_view[15] = 1.f;
        g_proj[0] = xs, g_proj[5] = ys, g_proj[10] = (f + n) / (n - f), g_proj[11] = -1.f, g_proj[14] = -2.f * f * n / (f - n); // for z -1..1, like the game's
        g_frame++;

        Constants k = {};
        for (int i = 0; i < 3; i++) k.right[i] = right[i], k.up[i] = up[i], k.fwd[i] = fwd[i], k.pos[i] = g_pos[i];
        k.proj[0] = xs, k.proj[1] = ys, k.proj[2] = (1.f - g_proj[10]) / 2, k.proj[3] = g_proj[14] / 2;
        auto draw = [&](ID3D11PixelShader* p, float x0, float y0, float x1, float y1, float a = 1) {
            const float rect[4] = {x0 / W, y0 / H, x1 / W, y1 / H}, col[4] = {1, 0, 1, a};
            memcpy(k.rect, rect, 16), memcpy(k.color, col, 16);
            ctx->UpdateSubresource(cb, 0, nullptr, &k, 0, 0);
            ctx->PSSetShader(p, nullptr, 0);
            ctx->Draw(4, 0);
        };
        const float w = float(W), h = float(H), mid = floorf(h / 2);
        auto hud = [&] {
            draw(ui, w / 2 - 10, mid - 1, w / 2 + 10, mid + 1), draw(ui, w / 2 - 1, mid - 10, w / 2 + 1, mid + 10); // crosshair
            draw(ui, w / 2 - 200, h - 60, w / 2 + 200, h - 10);                                                      // opaque bar
            draw(ui, 100, h / 2 - 150, 500, h / 2 + 150, 0.5f);                                                      // translucent panel
        };
        if (mode == "game" || mode == "gamesky" || mode == "merged" || mode == "cross")
        {
            const float none[4] = {};
            const bool cross = mode == "cross", merged = cross || mode == "merged";
            Target& to = merged ? g_mainT : g_worldT;
            ID3D11ShaderResourceView* const null = nullptr;
            ctx->OMSetRenderTargets(1, &g_hudT.rtv, g_hudT.dsv);
            ctx->ClearRenderTargetView(g_hudT.rtv, none), ctx->ClearDepthStencilView(g_hudT.dsv, 3, 1, 0);
            hud();
            for (int i = 0; i < 60; i++) ctx->Draw(0, 0);
            ctx->OMSetRenderTargets(1, &to.rtv, to.dsv);
            ctx->ClearRenderTargetView(to.rtv, none), ctx->ClearDepthStencilView(to.dsv, 3, 1, 0);
            draw(world, 0, 0, w, h);
            const bool sky = mode == "gamesky"; // looking at the sky: hardly more draws than the HUD
            for (int i = 0; i < (sky ? 80 : 400); i++) ctx->Draw(0, 0);
            ctx->ClearDepthStencilView(to.dsv, 3, 1, 0);
            draw(hand, w * .35f, h * .62f, w * .45f, h * .75f);
            if (cross) // on the world, under the HUD's bar (a crosshair's smear is too faint to measure): only what is smeared shows
            {
                ctx->OMSetBlendState(invert, nullptr, UINT_MAX), ctx->OMSetDepthStencilState(flat, 0); // no depth, or it counts as the hand
                draw(ui, w / 2 - 200, h - 60, w / 2 + 200, h - 10);
                ctx->OMSetBlendState(blend, nullptr, UINT_MAX), ctx->OMSetDepthStencilState(depth, 0);
            }
            ctx->OMSetRenderTargets(1, &g_mainT.rtv, nullptr);
            if (!merged) ctx->PSSetShaderResources(0, 1, &g_worldT.srv), draw(blit, 0, 0, w, h);
            ctx->OMSetBlendState(over, nullptr, UINT_MAX);
            ctx->PSSetShaderResources(0, 1, &g_hudT.srv), draw(layer, 0, 0, w, h);
            ctx->OMSetBlendState(blend, nullptr, UINT_MAX);
            ctx->PSSetShaderResources(0, 1, &null);
            ID3D11Texture2D* t = nullptr;
            CHECK(swap->GetBuffer(0, IID_PPV_ARGS(&t)));
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->ResolveSubresource(t, 0, g_mainT.tex, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            t->Release();
        }
        else
        {
            ctx->OMSetRenderTargets(1, &back, nullptr); // a flip swap chain unbinds it at every Present
            draw(world, 0, 0, w, h);
            if (mode != "noui") hud();
        }
        if (second) second->Present(0, 0);
        CHECK(swap->Present(0, 0));
    }
    fprintf(g_log, "quit after %u frames, client %s\n", g_frame, GetModuleHandleW(argv[1]) ? "still loaded" : "unloaded");
    fclose(g_log);
    ExitProcess(0);
}
