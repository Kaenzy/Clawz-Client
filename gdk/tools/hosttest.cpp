// A stand-in for the game to test the client without it: a D3D12 window (off screen, never activated) whose frames
// are built like the game's. World into its own target with its own depth, that depth copied into a second texture,
// then one fullscreen draw onto the back buffer and the UI's draws in the following command lists, all with the swap
// chain's depth view, submitted together right before Present. Loads a version's bin\Clawz126*-host.dll (build.bat host).
// Driven by hosttest.py: "host.cmd" in the data folder holds "<mode> <yaw deg/s> <forward blocks/s>";
// modes: ui, noui, merged (world and UI in one list), target (UI on a target that is then drawn on the back buffer),
// crosshair (1.26.71 in first person: the crosshair on the world's image in a list of its own, ahead of the HUD's),
// fade (the same behind a menu that covers a third of it),
// repaint (like the real game: the UI's list paints the world once more first), direct (the world straight on the back buffer),
// layers / layers2 (1.26.51: world and UI in several lists on one target that the last list puts on the back buffer; with / without a depth clear before the UI), msaa (1.26.51 with anti-aliasing: the same on a multisampled image that is resolved onto the back buffer), quit; once: resize, size (window and picture), picture (only that),
// chain (a new swap chain on the same window), all three "<mode> <w> <h>", window (a second window that presents too). D3D12 debug messages go to host.log.
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#pragma comment(lib, "d3d12.lib")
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

// A player 4 blocks in front of the camera, moving along with it. 0 none, 1 seen in first person, 2 the own one in third person.
static int g_actor;
static float g_actorBox[6];
extern "C" __declspec(dllexport) int HostActor(float* box)
{
    memcpy(box, g_actorBox, 24);
    return g_actor;
}

// The depth image behind a depth view.
static ID3D12Resource* g_depths[3];
// The renderer's swap chain, latency handle, ResizeBuffers1 flags and last size (Unlock FPS replaces the chain in a resize).
static IDXGISwapChain4* swap;
static HANDLE g_waitable;
static UINT g_swapFlags, g_lastWidth;
extern "C" __declspec(dllexport) void HostChain(void** to) { to[0] = &swap, to[1] = &g_waitable, to[2] = &g_swapFlags, to[3] = &g_lastWidth; }
static unsigned long long g_views[3];
extern "C" __declspec(dllexport) ID3D12Resource* HostDepth(unsigned long long view)
{
    for (int i = 0; i < 3; i++)
        if (g_views[i] == view) return g_depths[i];
    return nullptr;
}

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
        if (D > 0) { float h = (B - sqrt(D)) / A; float y = pos.y + r.y * h; if (h > (pos.w > 0 ? 6 : 0.05) && h < t && y > 0 && y < 4) { t = h; c = (i & 1) ? float3(.8, .85, .8) : float3(.05, .1, .1); } }
    }
    if (pos.w > 0) { // the player: stripes that stay where they are on the screen
        float2 q = normalize(fwd.xz) * 4; float3 a = (float3(q.x - .3, -pos.y, q.y - .3)) / r, b = (float3(q.x + .3, 1.8 - pos.y, q.y + .3)) / r;
        float3 e = min(a, b), l = max(a, b); float h = max(e.x, max(e.y, e.z));
        if (h < min(l.x, min(l.y, l.z)) && h > 0 && h < t) { t = h; c = frac(v.uv.x * 100) < .5 ? float3(.3, .9, .9) : float3(.02, .1, .5); }
    }
    O o; o.c = float4(c, 1); o.d = t > 9e5 ? 1 : saturate(proj.z + proj.w / t); return o;
})";

struct Constants { float right[4], up[4], fwd[4], pos[4], proj[4], rect[4], color[4]; };

static ID3D12Device* dev;
static ID3D12CommandQueue* queue;
static ID3D12Resource *backs[3], *worldColor, *worldDepth, *depthCopy, *uiDepth, *uiColor, *msColor, *msDepth;
static ID3D12DescriptorHeap *rtvHeap, *dsvHeap, *srvHeap;
static UINT W = 1920, H = 1009, rtvStep, dsvStep;
static int worldDsv = 0, uiDsv = 1; // slots; they swap on a resize: the game's targets can get each other's old slot too
constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

static D3D12_CPU_DESCRIPTOR_HANDLE Rtv(int i) { auto h = rtvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += i * rtvStep; return h; }
static D3D12_CPU_DESCRIPTOR_HANDLE Dsv(int i) { auto h = dsvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += i * dsvStep; return h; }
static ID3D12Resource* Texture(DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, DXGI_FORMAT clear, UINT samples = 1)
{
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, W, H, 1, 1, f, {samples, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
    D3D12_CLEAR_VALUE c = {clear};
    if (flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) c.DepthStencil.Depth = 1.f;
    ID3D12Resource* r = nullptr;
    CHECK(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, state, flags ? &c : nullptr, IID_PPV_ARGS(&r)));
    return r;
}
static void CreateTargets()
{
    for (int i = 0; i < 3; i++) CHECK(swap->GetBuffer(i, IID_PPV_ARGS(&backs[i]))), dev->CreateRenderTargetView(backs[i], nullptr, Rtv(i));
    worldColor = Texture(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, DXGI_FORMAT_R8G8B8A8_UNORM);
    worldDepth = Texture(DXGI_FORMAT_R24G8_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, DXGI_FORMAT_D24_UNORM_S8_UINT);
    depthCopy = Texture(DXGI_FORMAT_R24G8_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, kRead, DXGI_FORMAT_D24_UNORM_S8_UINT);
    uiDepth = Texture(DXGI_FORMAT_R24G8_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, DXGI_FORMAT_D24_UNORM_S8_UINT);
    uiColor = Texture(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, DXGI_FORMAT_R8G8B8A8_UNORM);
    msColor = Texture(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    msDepth = Texture(DXGI_FORMAT_R24G8_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, DXGI_FORMAT_D24_UNORM_S8_UINT, 4);
    for (int i = 5; i < 8; i++) dev->CreateRenderTargetView(msColor, nullptr, Rtv(i)); // the game has a view of it per frame in flight
    dev->CreateRenderTargetView(worldColor, nullptr, Rtv(3));
    dev->CreateRenderTargetView(uiColor, nullptr, Rtv(4));
    D3D12_DEPTH_STENCIL_VIEW_DESC dd = {DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12_DSV_DIMENSION_TEXTURE2D};
    const D3D12_DEPTH_STENCIL_VIEW_DESC md = {DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12_DSV_DIMENSION_TEXTURE2DMS};
    dev->CreateDepthStencilView(msDepth, &md, Dsv(2));
    dev->CreateDepthStencilView(worldDepth, &dd, Dsv(worldDsv));
    dev->CreateDepthStencilView(uiDepth, &dd, Dsv(uiDsv));
    auto srv = srvHeap->GetCPUDescriptorHandleForHeapStart();
    dev->CreateShaderResourceView(worldColor, nullptr, srv);
    srv.ptr += dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    dev->CreateShaderResourceView(uiColor, nullptr, srv);
}

int wmain(int argc, wchar_t** argv) // <client dll> <game version> [debug]
{
    if (argc < 3) return 1;
    wchar_t base[MAX_PATH];
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    const std::wstring dir = std::wstring(base) + L"\\Clawz\\" + argv[2] + L"\\", cmdFile = dir + L"host.cmd";
    CreateDirectoryW((std::wstring(base) + L"\\Clawz").c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    _wfopen_s(&g_log, (dir + L"host.log").c_str(), L"w");
    const bool debugLayer = argc > 3 && !wcscmp(argv[3], L"debug");
    if (debugLayer)
    {
        ID3D12Debug* debug = nullptr;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer(), debug->Release();
        else fprintf(g_log, "no debug layer (Graphics Tools not installed)\n");
    }
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW, wc.hInstance = GetModuleHandleW(nullptr), wc.lpszClassName = L"ClawzHost";
    RegisterClassW(&wc);
    HWND wnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"ClawzHost", L"Clawz test host", WS_POPUP, -20000, -20000, W, H, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(wnd, SW_SHOWNOACTIVATE);

    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)));
    ID3D12InfoQueue* info = nullptr;
    dev->QueryInterface(IID_PPV_ARGS(&info));
    D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT};
    CHECK(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)));
    DXGI_SWAP_CHAIN_DESC1 sd = {W, H, DXGI_FORMAT_R8G8B8A8_UNORM, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 3, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_DISCARD};
    IDXGISwapChain1 *swap1 = nullptr, *second = nullptr;
    CHECK(factory->CreateSwapChainForHwnd(queue, wnd, &sd, nullptr, nullptr, &swap1));
    CHECK(swap1->QueryInterface(IID_PPV_ARGS(&swap)));
    swap1->Release(), g_lastWidth = W; // like the game: one reference
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8};
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap)));
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 3};
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsvHeap)));
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvHeap)));
    rtvStep = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV), dsvStep = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    CreateTargets();

    // Root: 28 constants, one texture.
    D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1};
    D3D12_ROOT_PARAMETER rp[2] = {};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, rp[0].Constants.Num32BitValues = sizeof(Constants) / 4;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, rp[1].DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC rs = {2, rp};
    ID3DBlob *blob = nullptr, *err = nullptr;
    CHECK(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err));
    ID3D12RootSignature* root = nullptr;
    CHECK(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    auto shader = [&](const char* entry, const char* target) {
        ID3DBlob *b = nullptr, *e = nullptr;
        if (FAILED(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, entry, target, 0, 0, &b, &e))) fprintf(g_log, "%s\n", e ? static_cast<char*>(e->GetBufferPointer()) : "?"), fflush(g_log), ExitProcess(2);
        return b;
    };
    ID3DBlob* vs = shader("vs", "vs_5_0");
    ID3D12PipelineState *psoWorld, *psoBlit, *psoUi, *msWorld, *msUi, *msHand, *psoHand;
    auto pso = [&](const char* entry, bool depthWrite, bool blend, ID3D12PipelineState** out, UINT samples = 1) {
        ID3DBlob* ps = shader(entry, "ps_5_0");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC p = {};
        p.pRootSignature = root;
        p.VS = {vs->GetBufferPointer(), vs->GetBufferSize()}, p.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        auto& t = p.BlendState.RenderTarget[0];
        t = {blend, FALSE, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
        p.SampleMask = UINT_MAX;
        p.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE};
        p.DepthStencilState.DepthEnable = depthWrite, p.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL, p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        p.NumRenderTargets = 1, p.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM, p.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT, p.SampleDesc = {samples, 0};
        CHECK(dev->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(out)));
    };
    pso("world", true, false, &psoWorld), pso("blit", false, false, &psoBlit), pso("ui", false, true, &psoUi), pso("world", true, false, &msWorld, 4), pso("ui", false, true, &msUi, 4), pso("hand", true, false, &msHand, 4), pso("hand", true, false, &psoHand);

    constexpr int kLists = 5, kFrames = 3;
    ID3D12CommandAllocator* alloc[kFrames][kLists];
    ID3D12GraphicsCommandList* list[kLists];
    for (auto& f : alloc) for (auto& a : f) CHECK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)));
    for (int i = 0; i < kLists; i++) CHECK(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0][i], nullptr, IID_PPV_ARGS(&list[i]))), list[i]->Close();
    ID3D12Fence* fence = nullptr;
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 value = 0, done[kFrames] = {};
    auto waitFor = [&](UINT64 v) {
        if (fence->GetCompletedValue() >= v) return;
        fence->SetEventOnCompletion(v, event);
        // Going on would reuse what the GPU still reads.
        if (WaitForSingleObject(event, 30000) != WAIT_OBJECT_0) fprintf(g_log, "the GPU is stuck\n"), fflush(g_log), ExitProcess(6);
    };

    HMODULE client = LoadLibraryW(argv[1]);
    fprintf(g_log, "client %p, error %lu\n", client, client ? 0 : GetLastError()), fflush(g_log);
    if (!client) return 3;

    std::string mode = "ui";
    bool clearsMore = false, own = false, few = false;
    float yawRate = 90.f, forward = 0.f;
    int slot = 0, errors = 0;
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
                few = mode.size() > 3 && mode.ends_with("few"); // looking down: more draws into the other depth image than into the world's
                if (few) mode.resize(mode.size() - 3);
                clearsMore = mode == "f5msaa", own = mode == "f5own" || mode == "mobown";
                if (own) mode.resize(mode.size() - 3);
                if (mode == "f5msaa" || mode == "mobmsaa") g_actor = mode == "f5msaa" ? 2 : 1, mode = "msaa"; // the depth is cleared once more before the pass in the first
                else if (mode == "ui" || mode == "f5" || mode == "mob") g_actor = mode == "f5" ? 2 : mode == "mob" ? 1 : 0, mode = "ui"; // with a player in the picture
                fprintf(g_log, "mode %s yaw %.0f forward %.1f\n", mode.c_str(), yawRate, forward), fflush(g_log);
            }
        }
        if (mode == "quit") break;
        if (mode == "window")
        {
            HWND other = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"ClawzHost", L"second", WS_POPUP, -20000, -10000, 400, 300, nullptr, nullptr, wc.hInstance, nullptr);
            ShowWindow(other, SW_SHOWNOACTIVATE);
            DXGI_SWAP_CHAIN_DESC1 d = sd;
            d.Width = 400, d.Height = 300;
            CHECK(factory->CreateSwapChainForHwnd(queue, other, &d, nullptr, nullptr, &second));
            fprintf(g_log, "second window\n"), mode = "ui", yawRate = forward = 0.f;
        }
        const bool again = g_lastWidth != W; // the client asked for a resize
        if (again) mode = "size", yawRate = float(W), forward = float(H);
        const bool chain = mode == "chain", size = mode == "size";
        if (mode == "resize" || mode == "picture" || size || chain)
        {
            waitFor(value);
            for (auto& b : backs) b->Release();
            worldColor->Release(), worldDepth->Release(), depthCopy->Release(), uiDepth->Release(), uiColor->Release(), msColor->Release(), msDepth->Release();
            if (mode == "resize") W = W == 1920 ? 1280 : 1920, H = H == 1009 ? 720 : 1009;
            else W = UINT(yawRate), H = UINT(forward), yawRate = forward = 0.f;
            if (size || chain) SetWindowPos(wnd, nullptr, 0, 0, W, H, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            if (chain)
            {
                swap->Release(); // the client must have let go of it when the next one is made
                sd.Width = W, sd.Height = H;
                const HRESULT hr = factory->CreateSwapChainForHwnd(queue, wnd, &sd, nullptr, nullptr, &swap1);
                fprintf(g_log, "new swap chain %08lX\n", hr), fflush(g_log);
                if (FAILED(hr)) return 5;
                CHECK(swap1->QueryInterface(IID_PPV_ARGS(&swap)));
                swap1->Release(), g_swapFlags = 0;
            }
            else if (size) // like the game: ResizeBuffers1
            {
                const UINT masks[3] = {1, 1, 1};
                IUnknown* queues[3] = {queue, queue, queue};
                CHECK(swap->ResizeBuffers1(3, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, g_swapFlags, masks, queues));
            }
            else CHECK(swap->ResizeBuffers(3, W, H, DXGI_FORMAT_R8G8B8A8_UNORM, g_swapFlags));
            g_lastWidth = W;
            std::swap(worldDsv, uiDsv);
            CreateTargets();
            fprintf(g_log, "resized to %ux%u\n", W, H);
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
        g_proj[0] = xs, g_proj[5] = ys, g_proj[10] = (f + n) / (n - f), g_proj[11] = -1.f, g_proj[14] = -2.f * f * n / (f - n); // for z -1..1, like the game's; its depth image has 0..1
        g_frame++;

        waitFor(done[slot]);
        Constants k = {};
        for (int i = 0; i < 3; i++) k.right[i] = right[i], k.up[i] = up[i], k.fwd[i] = fwd[i], k.pos[i] = g_pos[i];
        k.proj[0] = xs, k.proj[1] = ys, k.proj[2] = (1.f - g_proj[10]) / 2, k.proj[3] = g_proj[14] / 2;
        k.pos[3] = float(g_actor);
        const float ax = g_pos[0] - s * 4.f, az = g_pos[2] + c * 4.f, box[6] = {ax - .3f, 0.f, az - .3f, ax + .3f, 1.8f, az + .3f};
        memcpy(g_actorBox, box, sizeof box);
        const UINT bi = swap->GetCurrentBackBufferIndex();
        auto begin = [&](int i, int rtv, int dsv) {
            alloc[slot][i]->Reset(), list[i]->Reset(alloc[slot][i], nullptr);
            list[i]->SetGraphicsRootSignature(root);
            list[i]->SetDescriptorHeaps(1, &srvHeap);
            list[i]->SetGraphicsRootDescriptorTable(1, srvHeap->GetGPUDescriptorHandleForHeapStart());
            list[i]->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            const D3D12_VIEWPORT vp = {0, 0, float(W), float(H), 0, 1};
            const D3D12_RECT sc = {0, 0, LONG(W), LONG(H)};
            list[i]->RSSetViewports(1, &vp), list[i]->RSSetScissorRects(1, &sc);
            const auto r = Rtv(rtv), d = Dsv(max(dsv, 0));
            list[i]->OMSetRenderTargets(1, &r, FALSE, dsv < 0 ? nullptr : &d);
        };
        auto barrier = [&](int i, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
            D3D12_RESOURCE_BARRIER x = {};
            x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
            list[i]->ResourceBarrier(1, &x);
        };
        auto draw = [&](int i, ID3D12PipelineState* p, float x0, float y0, float x1, float y1, float r = 0, float g = 0, float b = 0, float a = 1) {
            const float rect[4] = {x0 / W, y0 / H, x1 / W, y1 / H}, col[4] = {r, g, b, a};
            memcpy(k.rect, rect, 16), memcpy(k.color, col, 16);
            list[i]->SetPipelineState(p);
            list[i]->SetGraphicsRoot32BitConstants(0, sizeof k / 4, &k, 0);
            list[i]->DrawInstanced(4, 1, 0, 0);
        };
        const float w = float(W), h = float(H);
        const float mid = floorf(h / 2); // the crosshair on whole pixels: anti-aliased otherwise
        for (int i = 0; i < 3; i++) g_views[i] = Dsv(i).ptr, g_depths[i] = i == 2 ? msDepth : i == uiDsv ? uiDepth : worldDepth;
        begin(0, 3, worldDsv);
        barrier(0, worldColor, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        draw(0, psoWorld, 0, 0, w, h);
        const bool repaint = mode == "repaint", direct = mode == "direct";
        if (own) // the world in a target and depth image of its own, and no copy of it either
        {
            draw(0, psoWorld, 0, 0, w, h), draw(0, psoWorld, 0, 0, w, h);
            if (g_actor == 1) list[0]->ClearDepthStencilView(Dsv(worldDsv), D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr), draw(0, psoHand, w * .35f, h * .62f, w * .45f, h * .75f);
        }
        if (!repaint) barrier(0, worldColor, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (mode != "msaa" && !own) // like the game: no copy with anti-aliasing
        {
        barrier(0, worldDepth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        barrier(0, depthCopy, kRead, D3D12_RESOURCE_STATE_COPY_DEST);
        list[0]->CopyResource(depthCopy, worldDepth);
        barrier(0, depthCopy, D3D12_RESOURCE_STATE_COPY_DEST, kRead);
        barrier(0, worldDepth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        }
        const bool msaa = mode == "msaa", layers = msaa || mode == "layers" || mode == "layers2", fade = mode == "fade", cross = mode == "crosshair" || fade, target = mode == "target" || cross || (layers && !msaa);
        const int on = msaa ? 5 + bi : target ? 4 : bi, z = msaa ? 2 : uiDsv;
        ID3D12PipelineState *world = msaa ? msWorld : psoWorld, *hud = msaa ? msUi : psoUi;
        begin(1, on, z);
        if (msaa) barrier(1, msColor, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (!layers) barrier(1, backs[bi], D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (target) barrier(1, uiColor, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (repaint) barrier(1, worldColor, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (direct || layers) list[1]->ClearDepthStencilView(Dsv(z), D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr);
        draw(1, direct || layers ? world : psoBlit, 0, 0, w, h);
        for (int i = 0; few && i < 8; i++) draw(1, psoBlit, 0, 0, w, h);
        const bool merged = mode == "merged" || direct;
        begin(2, on, z), begin(3, on, z);
        if (repaint) draw(2, psoBlit, 0, 0, w, h);
        if (layers)
        {
            for (int i = 0; i < 3; i++) list[2]->ClearDepthStencilView(Dsv(z), D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr), draw(2, world, 0, 0, w, h);
            if (msaa) draw(2, world, 0, 0, w, h), draw(2, world, 0, 0, w, h); // the world has the most draws
            if (msaa && g_actor == 1) // first person: the hand, after a clear of its own
                list[2]->ClearDepthStencilView(Dsv(z), D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr), draw(2, msHand, w * .35f, h * .62f, w * .45f, h * .75f);
            if (clearsMore) list[2]->ClearDepthStencilView(Dsv(z), D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr);
            if (mode != "layers2") list[3]->ClearDepthStencilView(Dsv(z), D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, nullptr);
        }
        if (mode != "noui")
        {
            const int a = merged ? 1 : layers ? 3 : 2, b = merged ? 1 : 3;
            for (int i = 1; fade && i < 48; i += 3) draw(b, hud, i * w / 48, 0, (i + 1) * w / 48, h, 0, i % 7 / 7.f, 0);
            draw(a, hud, w / 2 - 10, mid - 1, w / 2 + 10, mid + 1, 1, 0, 1);     // crosshair
            draw(a, hud, w / 2 - 1, mid - 10, w / 2 + 1, mid + 10, 1, 0, 1);
            draw(cross ? b : a, hud, w / 2 - 200, h - 60, w / 2 + 200, h - 10, 1, 0, 1);         // opaque bar
            draw(b, hud, 100, h / 2 - 150, 500, h / 2 + 150, 1, 0, 1, 0.5f);         // translucent panel
        }
        begin(4, bi, -1);
        if (layers && !msaa) barrier(4, backs[bi], D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (msaa)
        {
            barrier(4, msColor, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            barrier(4, backs[bi], D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            list[4]->ResolveSubresource(backs[bi], 0, msColor, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            barrier(4, backs[bi], D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_PRESENT);
        }
        if (target)
        {
            barrier(3, uiColor, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            auto srv = srvHeap->GetGPUDescriptorHandleForHeapStart();
            srv.ptr += dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            list[4]->SetGraphicsRootDescriptorTable(1, srv);
            draw(4, psoBlit, 0, 0, w, h);
        }
        if (!msaa) barrier(4, backs[bi], D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        ID3D12CommandList* all[kLists];
        for (int i = 0; i < kLists; i++) CHECK(list[i]->Close()), all[i] = list[i];
        queue->ExecuteCommandLists(kLists, all);
        if (second) second->Present(0, 0);
        const HRESULT hr = swap->Present(0, 0);
        if (FAILED(hr)) { fprintf(g_log, "Present %08lX, removed %08lX\n", hr, dev->GetDeviceRemovedReason()), fflush(g_log); return 4; }
        queue->Signal(fence, ++value), done[slot] = value;
        slot = (slot + 1) % kFrames;
        if (info)
        {
            for (UINT64 i = 0, count = info->GetNumStoredMessages(); i < count; i++)
            {
                static char buf[8192];
                SIZE_T len = sizeof buf;
                auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf);
                if (SUCCEEDED(info->GetMessage(i, m, &len)) && m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING &&
                    m->ID != D3D12_MESSAGE_ID_CREATERESOURCE_STATE_IGNORED && // D3D11On12's own buffers
                    m->ID != D3D12_MESSAGE_ID(916) &&                        // its CreateWrappedResource asking whether a texture is shared
                    errors++ < 60)
                    fprintf(g_log, "d3d12 frame %u severity %d id %d: %s\n", g_frame, m->Severity, m->ID, m->pDescription);
            }
            info->ClearStoredMessages(), fflush(g_log);
        }
    }
    waitFor(value);
    fprintf(g_log, "quit after %u frames, client %s, %d d3d12 messages\n", g_frame, GetModuleHandleW(argv[1]) ? "still loaded" : "unloaded", errors);
    fclose(g_log);
    ExitProcess(0);
}
