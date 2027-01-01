// Clawz for Minecraft Bedrock 1.26.51 and newer (GDK, Win32 window, RenderDragon on D3D12).
// The client UI is Dear ImGui on D3D11: with a D3D12 swap chain it runs through D3D11On12 on the game's
// direct command queue (captured in ExecuteCommandLists), drawing into wrapped back buffers; a D3D11
// swap chain (the game's fallback renderer: old graphics cards, or a Windows whose d3d12.dll is broken) is drawn into
// directly, with a device state of our own. So d3d12.dll is optional and must not be linked.
#include <utility>
#include <windows.h>
#include <d3d11_1.h>
#include <d3d11on12.h>
#include "depth12.h"
#include "world.h"
#include "world11.h"
#include <d3d12.h>
#include <dxgi1_6.h>
#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "menu.h"
#include "modules.h"
#include "platform.h"
#include "game.h"
#include "build.h"
#include "config.h"
#include "blur.h"
#include "packcover.h"
#include "modules/render/pauselimit.h"
#include "backdrop.h"
#include "icons.h"
#include "doll.h"
#include "state.h"
#include "paths.h"
#include "discord.h"
#include "graphicsapi.h"
#include "lag.h"
#include "watchdog.h"
#include "gameinput.h"
#include "uitree.h"
#include <algorithm>
#include <vector>

std::atomic<bool> g_unload = false;

namespace
{
    using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
    using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
    using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
    using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*);
    using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

    PresentFn oPresent;
    Present1Fn oPresent1;
    ResizeBuffersFn oResizeBuffers;
    ResizeBuffers1Fn oResizeBuffers1;
    ExecuteFn oExecute;
    using CreateForHwndFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
    CreateForHwndFn oCreateForHwnd;
    void* g_targets[6]; // Present, ResizeBuffers, Present1, ResizeBuffers1, ExecuteCommandLists, CreateSwapChainForHwnd

    HMODULE g_module;
    HWND g_hwnd;
    ID3D11Device* g_device;
    ID3D11DeviceContext* g_context;
    bool g_ready, g_failed;
    float g_width, g_height;
    LARGE_INTEGER g_freq, g_lastTime;
    thread_local bool t_inPresent;

    // D3D12 path.
    std::atomic<ID3D12CommandQueue*> g_queue = nullptr; // the game's direct queue
    ID3D12Device* g_device12;
    ID3D11On12Device* g_on12;
    IDXGISwapChain3* g_swap3; // the game's swap chain, for the back buffer index
    IDXGISwapChain* g_swap;   // the one the buffers belong to (D3D12: kept alive by g_swap3)
    UINT g_swapW, g_swapH, g_swapCount;
    // Per swap chain, found out again when it is resized or replaced.
    IDXGISwapChain* g_tearingSwap = nullptr;
    bool g_tearing = false, g_latencyUnsupported = false;
    UINT g_latencyApplied = 0, g_latencyOriginal = 0; // applied 0 = the game's own value is in place
    struct Buffer
    {
        ID3D11Texture2D* tex = nullptr; // wrapped back buffer (D3D12) or the back buffer itself (D3D11)
        ID3D11RenderTargetView* rtv = nullptr;
    };
    std::vector<Buffer> g_buffers;
    bool g_d3d12;

    // D3D11 path: the context is the game's. Everything set on it while we draw goes into this state, the game's stays as it was.
    ID3DDeviceContextState* g_ownState = nullptr;
    ID3D11DeviceContext1* g_context1 = nullptr;
    class OwnState
    {
    public:
        OwnState() { if (g_ownState) g_context1->SwapDeviceContextState(g_ownState, &m_game); }
        ~OwnState()
        {
            if (!m_game) return;
            g_context->ClearState(); // ours: it would keep the back buffer, and the game couldn't resize it
            g_context1->SwapDeviceContextState(m_game, nullptr);
            m_game->Release();
        }
        OwnState(const OwnState&) = delete;
        OwnState& operator=(const OwnState&) = delete;

    private:
        ID3DDeviceContextState* m_game = nullptr;
    };

    void ReleaseBuffers()
    {
        for (Buffer& b : g_buffers)
        {
            if (b.rtv) b.rtv->Release();
            if (b.tex) b.tex->Release();
        }
        g_buffers.clear();
        World11::Forget();
        if (g_d3d12) Depth12::ClearBackBuffers(); // a submit before the next Present must not use the old ones
        if (g_context)
        {
            if (!g_ownState) g_context->ClearState();
            g_context->Flush();
        }
        g_tearingSwap = nullptr;
    }

    // Nothing of ours may hold a swap chain the game replaces: Windows allows one per window (E_ACCESSDENIED).
    void ForgetSwapChain()
    {
        ReleaseBuffers();
        if (g_swap3) g_swap3->Release();
        g_swap3 = nullptr, g_swap = nullptr;
        g_latencyUnsupported = false, g_latencyApplied = g_latencyOriginal = 0;
    }

    // Before drawing: is this the game window's swap chain, and do our buffers still fit it? The game can present other
    // windows' chains too, and gets a new one when it starts its renderer again.
    bool FollowSwapChain(IDXGISwapChain* swap)
    {
        DXGI_SWAP_CHAIN_DESC sd{};
        if (FAILED(swap->GetDesc(&sd))) return false;
        if (swap != g_swap)
        {
            if (g_swap && sd.OutputWindow != g_hwnd && IsWindow(g_hwnd)) return false; // another window
            const bool first = !g_swap;
            ForgetSwapChain();
            if (g_d3d12)
            {
                ID3D12Device* dev = nullptr;
                const bool same = SUCCEEDED(swap->GetDevice(IID_PPV_ARGS(&dev))) && dev == g_device12;
                if (dev) dev->Release();
                if (!same)
                {
                    Log("renderer: the game changed its graphics device, client UI off until it is started again");
                    g_failed = true;
                    return false;
                }
                if (FAILED(swap->QueryInterface(IID_PPV_ARGS(&g_swap3)))) return false;
            }
            g_swap = swap;
            if (sd.OutputWindow && sd.OutputWindow != g_hwnd) Platform::Follow(g_hwnd = sd.OutputWindow);
            if (!first) Log("renderer: new swap chain %p", swap);
        }
        else if (!g_buffers.empty() && (sd.BufferDesc.Width != g_swapW || sd.BufferDesc.Height != g_swapH || sd.BufferCount != g_swapCount))
        {
            Log("renderer: swap chain changed to %ux%u without a resize call", sd.BufferDesc.Width, sd.BufferDesc.Height);
            ReleaseBuffers();
        }
        g_swapW = sd.BufferDesc.Width, g_swapH = sd.BufferDesc.Height, g_swapCount = sd.BufferCount;
        return true;
    }

    bool CreateRtv(Buffer& b)
    {
        D3D11_TEXTURE2D_DESC desc;
        b.tex->GetDesc(&desc);
        g_width = static_cast<float>(desc.Width);
        g_height = static_cast<float>(desc.Height);
        D3D11_RENDER_TARGET_VIEW_DESC rtv = {};
        rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rtv.Format = desc.Format;
        if (desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS) rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS) rtv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        return SUCCEEDED(g_device->CreateRenderTargetView(b.tex, &rtv, &b.rtv));
    }

    bool CreateBuffers(IDXGISwapChain* swap)
    {
        DXGI_SWAP_CHAIN_DESC sd{};
        if (FAILED(swap->GetDesc(&sd))) return false;
        if (!g_d3d12)
        {
            Buffer b;
            if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&b.tex)))) return false;
            g_buffers.push_back(b);
            return CreateRtv(g_buffers.back());
        }
        Depth12::ClearBackBuffers();
        for (UINT i = 0; i < sd.BufferCount; ++i)
        {
            ID3D12Resource* res = nullptr;
            if (FAILED(swap->GetBuffer(i, IID_PPV_ARGS(&res)))) return false;
            Depth12::AddBackBuffer(res);
            Buffer b;
            D3D11_RESOURCE_FLAGS flags = {D3D11_BIND_RENDER_TARGET};
            HRESULT hr = g_on12->CreateWrappedResource(res, &flags, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_PRESENT,
                                                       IID_PPV_ARGS(&b.tex));
            res->Release();
            if (FAILED(hr)) return false;
            g_buffers.push_back(b);
            if (!CreateRtv(g_buffers.back())) return false;
        }
        Log("renderer: %u back buffers %.0fx%.0f format %d", sd.BufferCount, g_width, g_height, sd.BufferDesc.Format);
        return true;
    }

    bool WorldPass11(ID3D11Texture2D* world);
    bool InitRenderer(IDXGISwapChain* swap)
    {
        if (SUCCEEDED(swap->GetDevice(IID_PPV_ARGS(&g_device12))))
        {
            ID3D12CommandQueue* queue = g_queue;
            if (!queue) return false; // not seen yet: try again next frame
            g_d3d12 = true;
            IUnknown* queues[] = {queue};
            HRESULT hr = D3D11On12CreateDevice(g_device12, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, queues, 1, 0, &g_device, &g_context, nullptr);
            if (FAILED(hr) || FAILED(g_device->QueryInterface(IID_PPV_ARGS(&g_on12))))
            {
                Log("renderer: D3D11On12CreateDevice failed (%08lX)", hr);
                g_failed = true;
                return false;
            }
            Log("renderer: D3D12 swap chain, drawing through D3D11On12 (queue %p)", queue);
        }
        else if (SUCCEEDED(swap->GetDevice(IID_PPV_ARGS(&g_device))))
        {
            g_device->GetImmediateContext(&g_context);
            ID3D11Device1* device1 = nullptr;
            const D3D_FEATURE_LEVEL level = g_device->GetFeatureLevel();
            const UINT flags = g_device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0;
            HRESULT hr = g_device->QueryInterface(IID_PPV_ARGS(&device1));
            if (SUCCEEDED(hr)) hr = g_context->QueryInterface(IID_PPV_ARGS(&g_context1));
            if (SUCCEEDED(hr)) hr = device1->CreateDeviceContextState(flags, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &g_ownState);
            if (device1) device1->Release();
            GraphicsApi::on11 = true;
            Log("renderer: D3D11 swap chain, own state %08lX", hr);
            if (g_ownState) World11::Install(g_device, g_context, &WorldPass11); // else the finished frame is blurred
        }
        else
        {
            Log("renderer: unknown swap chain device");
            g_failed = true;
            return false;
        }

        DXGI_SWAP_CHAIN_DESC sd{};
        swap->GetDesc(&sd);
        g_hwnd = sd.OutputWindow ? sd.OutputWindow : Platform::FindGameWindow();
        ImGui::CreateContext();
        Menu::Init();
        ImGui_ImplDX11_Init(g_device, g_context);
        Icons::Init(g_device, g_context);
        Doll::Init(g_device, g_context);
        QueryPerformanceFrequency(&g_freq);
        QueryPerformanceCounter(&g_lastTime);
        Platform::Install(g_hwnd);
        return true;
    }

    // Debug aid: creating "clawz.shot" in the data folder saves the next frame (with the client UI)
    // as clawz-shot.bmp next to it.
    void SaveScreenshotIfRequested([[maybe_unused]] ID3D11Texture2D* back)
    {
        static ULONGLONG lastCheck = 0;
        if (GetTickCount64() - lastCheck < 250) return;
        lastCheck = GetTickCount64();
        const std::wstring flag = Paths::DirW() + L"clawz.shot", out = Paths::DirW() + L"clawz-shot.bmp";
        if (GetFileAttributesW(flag.c_str()) == INVALID_FILE_ATTRIBUTES) return;
        DeleteFileW(flag.c_str());
        D3D11_TEXTURE2D_DESC desc;
        back->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        ID3D11Texture2D* staging = nullptr;
        if (FAILED(g_device->CreateTexture2D(&desc, nullptr, &staging))) return;
        g_context->CopyResource(staging, back);
        D3D11_MAPPED_SUBRESOURCE map;
        if (SUCCEEDED(g_context->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
        {
            const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
            const DWORD rowBytes = desc.Width * 3, pad = (4 - rowBytes % 4) % 4, size = (rowBytes + pad) * desc.Height;
            BITMAPFILEHEADER fh = {0x4D42, 54 + size, 0, 0, 54};
            BITMAPINFOHEADER ih = {sizeof ih, static_cast<LONG>(desc.Width), -static_cast<LONG>(desc.Height), 1, 24};
            HANDLE f = CreateFileW(out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE)
            {
                DWORD written;
                WriteFile(f, &fh, sizeof fh, &written, nullptr);
                WriteFile(f, &ih, sizeof ih, &written, nullptr);
                std::vector<uint8_t> row(rowBytes + pad);
                for (UINT y = 0; y < desc.Height; ++y)
                {
                    const uint8_t* src = static_cast<const uint8_t*>(map.pData) + y * map.RowPitch;
                    for (UINT x = 0; x < desc.Width; ++x)
                    {
                        const uint8_t* px = src + x * 4;
                        row[x * 3 + 0] = bgra ? px[0] : px[2];
                        row[x * 3 + 1] = px[1];
                        row[x * 3 + 2] = bgra ? px[2] : px[0];
                    }
                    WriteFile(f, row.data(), static_cast<DWORD>(row.size()), &written, nullptr);
                }
                CloseHandle(f);
                Log("screenshot saved (%ux%u)", desc.Width, desc.Height);
            }
            g_context->Unmap(staging, 0);
        }
        staging->Release();
    }

    // Steady FPS readout for the HUD: frames counted over half-second windows.
    void UpdateFps(LONGLONG now)
    {
        static LONGLONG windowStart = 0;
        static int frames = 0;
        ++frames;
        if (!windowStart) windowStart = now;
        const double elapsed = static_cast<double>(now - windowStart) / g_freq.QuadPart;
        if (elapsed < 0.5) return;
        State::fps = static_cast<float>(frames / elapsed);
        windowStart = now;
        frames = 0;
    }

    float g_frameDt = 1.f / 60.f;
    void RunMotionBlur(ID3D11Texture2D* image)
    {
        const int style = State::motionBlurStyle;
        // Trails alone leave a HUD that doesn't move as it is: without "Keep HUD sharp" it is smeared like the rest.
        if (style != 3 || !State::blurKeepHudSharp) MotionBlur::ApplyCamera(g_device, g_context, image, CurrentBlurParams());
        if (style == 1 || style == 3) MotionBlur::ApplyClassic(g_device, g_context, image, State::motionBlur, g_frameDt);
    }
    // The world pass (Depth12): motion blur and saturation on the world, before the game draws its UI on it.
    bool g_blurWorld = false; // this world pass blurs
    bool g_saturated = false; // this frame's world has its colors
    bool SaturateWorld()
    {
#ifdef CLAWZ_HOST
        const bool inWorld = true;
#else
        const bool inWorld = !State::gameCursorVisible; // screens can cover the world, which looks like a wrong place
#endif
        return MotionBlur::saturation != 1.f && MotionBlur::saturateWorldOnly && inWorld;
    }
    bool WorldPassNeeded()
    {
        g_blurWorld = State::motionBlur > 0.f && State::blurKeepHudSharp && PrepareMotionBlur();
        return g_blurWorld || SaturateWorld();
    }
    void BlurImage(ID3D11Texture2D* world)
    {
        if (State::blurNeedsDepth)
        {
            float a = 0.f, b = 0.f;
            const bool have = World::DepthProjection(a, b);
            ID3D11ShaderResourceView *hand = nullptr, *depth = !have ? nullptr : !g_d3d12 ? World11::Depth(hand) : Depth12::Acquire(g_on12, g_device, static_cast<UINT>(g_width), static_cast<UINT>(g_height), hand);
            MotionBlur::SetDepth(depth, a, b, hand);
        }
        RunMotionBlur(world);
        MotionBlur::SetDepth(nullptr, 0.f, 0.f);
    }
    void WorldPass(ID3D11Texture2D* world)
    {
        if (g_blurWorld) BlurImage(world);
        if (SaturateWorld()) MotionBlur::Saturate(g_device, g_context, world, MotionBlur::saturation), g_saturated = true;
    }

    // The same in a D3D11 game, inside one of its draws (World11). Never OwnState here: SwapDeviceContextState exchanges every function
    // of the context until the next call (seen in its vtable), and the draw we are in goes on in the old one: black world, driver resets.
    // The passes put back what they set (StateBackup in blur.cpp), copies and resolves set nothing.
    ID3D11Texture2D* g_flat = nullptr; // a multisampled world, resolved
    bool WorldPass11(ID3D11Texture2D* world)
    {
        if (g_unload || !WorldPassNeeded()) return false;
        D3D11_TEXTURE2D_DESC d, have = {};
        world->GetDesc(&d);
        if (d.SampleDesc.Count == 1) return WorldPass(world), true;
        ID3D11RenderTargetView* target = nullptr;
        if (g_flat) g_flat->GetDesc(&have);
        if (g_flat && (have.Width != d.Width || have.Height != d.Height || have.Format != d.Format)) g_flat->Release(), g_flat = nullptr;
        if (FAILED(g_device->CreateRenderTargetView(world, nullptr, &target))) return false;
        d.SampleDesc = {1, 0}, d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, d.MiscFlags = 0;
        const bool ok = g_flat || SUCCEEDED(g_device->CreateTexture2D(&d, nullptr, &g_flat));
        if (ok)
        {
            g_context->ResolveSubresource(g_flat, 0, world, 0, d.Format);
            WorldPass(g_flat);
            MotionBlur::Put(g_device, g_context, g_flat, target);
        }
        target->Release();
        return ok;
    }

    void RenderFrame(IDXGISwapChain* swap)
    {
        if (t_inPresent || g_unload || g_failed) return;
        t_inPresent = true;
        if (!g_ready) g_ready = InitRenderer(swap);
        OwnState own;
        if (g_ready && FollowSwapChain(swap) && (!g_buffers.empty() || CreateBuffers(swap)))
        {
            UINT index = 0;
            if (g_swap3) index = g_swap3->GetCurrentBackBufferIndex();
            if (index < g_buffers.size())
            {
                Buffer& b = g_buffers[index];
                if (g_d3d12) g_on12->AcquireWrappedResources(reinterpret_cast<ID3D11Resource**>(&b.tex), 1);

                LARGE_INTEGER now;
                QueryPerformanceCounter(&now);
                ImGuiIO& io = ImGui::GetIO();
                io.DeltaTime = std::max(static_cast<float>(now.QuadPart - g_lastTime.QuadPart) / g_freq.QuadPart, 1e-5f);
                io.DisplaySize = {g_width, g_height};
                g_lastTime = now;
                UpdateFps(now.QuadPart);
                Game::Frame();

                // Motion blur runs in the world pass, before the game's UI is drawn. Only with "Keep HUD sharp" off
                // is it applied here, to the finished frame.
                g_frameDt = io.DeltaTime;
                static bool wanted = false; // off while the menu or a screen is open
                if (const bool want = (State::motionBlur > 0.f && State::blurKeepHudSharp) || SaturateWorld(); want != wanted)
                    if (wanted = want) Depth12::RetryWorldPass();
                const bool blur = State::motionBlur > 0.f, worldPass = wanted && !(g_d3d12 ? Depth12::WorldPassFails() : World11::Fails());
                if (g_d3d12)
                {
                    Depth12::SetWorldPass(g_on12, g_device, g_context, &WorldPassNeeded, &WorldPass);
                    Depth12::WantWorld(worldPass);
                    if (worldPass) Depth12::CheckFrame(b.tex);
                }
                if (!blur) MotionBlur::Reset();
                else if (!(worldPass && State::blurKeepHudSharp) && PrepareMotionBlur())
                {
                    BlurImage(b.tex);
                    if (g_d3d12) Depth12::ReleaseFrame(g_on12);
                }

                // Also "World only" when this frame's world had no pass (its place is looked up, a screen is open): the colors would flash.
                if (const float amount = MotionBlur::saturation; amount != 1.f && !g_saturated) MotionBlur::Saturate(g_device, g_context, b.tex, amount);
                g_saturated = false;
                PackCover::Render(g_device, g_context, b.tex, b.rtv);

                Menu::PollInput(g_hwnd, g_width, g_height);
                ImGui_ImplDX11_NewFrame();
                ImGui::NewFrame();
                Doll::NewFrame();
                Menu::Draw();
                PackCover::Label();
                ImGui::Render();
                Backdrop::Apply(g_device, g_context, b.tex, b.rtv, Menu::BackdropBlur()); // frosted glass behind the menu
                g_context->OMSetRenderTargets(1, &b.rtv, nullptr);
                // Nothing to draw (HUD hidden while the game is paused): the backend would still map new buffers each frame, and
                // without a draw D3D11On12 submits nothing, so it never gets them back (35 to 100 MB a second).
                ImDrawData* const draw = ImGui::GetDrawData();
                bool texture = false; // the font atlas changed
                if (draw->Textures)
                    for (const ImTextureData* t : *draw->Textures) texture |= t->Status != ImTextureStatus_OK;
                if (draw->TotalVtxCount > 0 || texture) ImGui_ImplDX11_RenderDrawData(draw);
                SaveScreenshotIfRequested(b.tex);

                if (g_d3d12)
                {
                    g_on12->ReleaseWrappedResources(reinterpret_cast<ID3D11Resource**>(&b.tex), 1);
                    g_context->Flush(); // submit to the game's queue before it presents
                }
            }
        }
        t_inPresent = false;
    }

    // Unlock FPS (State::vsyncOff): sync interval 0 + DXGI_PRESENT_ALLOW_TEARING (when the swap chain
    // allows it) uncaps the frame rate; State::fpsLimit > 0 caps it with a steady cadence.
    LONGLONG g_nextFrame = 0;

    bool TearingAllowed(IDXGISwapChain* swap)
    {
        if (swap != g_tearingSwap)
        {
            g_tearingSwap = swap;
            DXGI_SWAP_CHAIN_DESC desc{};
            g_tearing = SUCCEEDED(swap->GetDesc(&desc)) && (desc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
            Log("present: tearing %s", g_tearing ? "allowed" : "not allowed");
        }
        return g_tearing;
    }

    // Optional FPS cap: high-resolution timer for most of the wait, spin for the last ~1 ms.
    void LimitFrameRate(float cap)
    {
        if (cap <= 0.f)
        {
            g_nextFrame = 0;
            return;
        }
        static HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        const LONGLONG period = static_cast<LONGLONG>(g_freq.QuadPart / cap);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (g_nextFrame && now.QuadPart < g_nextFrame)
        {
            const LONGLONG ms = g_freq.QuadPart / 1000;
            const LONGLONG remaining = g_nextFrame - now.QuadPart;
            if (remaining > ms)
            {
                LARGE_INTEGER due;
                due.QuadPart = -((remaining - ms) * 10000000 / g_freq.QuadPart);
                if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
                else Sleep(static_cast<DWORD>((remaining - ms) / ms));
            }
            do
            {
                YieldProcessor();
                QueryPerformanceCounter(&now);
            } while (now.QuadPart < g_nextFrame);
        }
        // Keep a steady cadence; after a slow frame start over instead of rushing to catch up.
        g_nextFrame = g_nextFrame && now.QuadPart - g_nextFrame < period ? g_nextFrame + period : now.QuadPart + period;
    }

    // Low latency: at most one frame queued ahead of the GPU. On a D3D12 swap chain this is the swap
    // chain's own setting, which DXGI only accepts when it was created with the waitable-object flag.
    void ApplyFrameLatency(IDXGISwapChain* swap)
    {
        UINT &applied = g_latencyApplied, &original = g_latencyOriginal;
        bool& unsupported = g_latencyUnsupported;
        const bool low = State::vsyncOff && State::lowLatency;
        if (swap != g_swap || unsupported || low == (applied != 0)) return;
        IDXGISwapChain2* swap2 = nullptr;
        if (FAILED(swap->QueryInterface(IID_PPV_ARGS(&swap2)))) return;
        if (low && FAILED(swap2->GetMaximumFrameLatency(&original))) unsupported = true;
        const UINT want = low ? 1 : original;
        const HRESULT hr = unsupported ? E_FAIL : swap2->SetMaximumFrameLatency(want);
        swap2->Release();
        if (SUCCEEDED(hr)) applied = low ? want : 0;
        else unsupported = true;
        Log("present: max frame latency %u (game's own %u) -> %08lX", want, original, hr);
    }

    // Unload: modules put the game's own values back when they switch off (options, patches), which calls
    // game code. The thread that presents does it; our own thread only waits (the 1.1.5 client hung and
    // crashed when that ran on the wrong thread).
    std::atomic<DWORD> g_presentThread = 0;
    std::atomic<bool> g_switchingOff = false;
    const HANDLE g_modulesOff = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    void SwitchModulesOff()
    {
        if (g_switchingOff.exchange(true)) return;
        Config::Save(); // first: it saves which modules are on
        Modules::DisableAll();
        SetEvent(g_modulesOff);
    }

    void AskForTearing(IDXGISwapChain* swap);
    bool g_released = false;
    std::atomic<int> g_releaseState = 0; // 1 = asked for, 2 = under way or done
    const HANDLE g_graphicsOff = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    void ReleaseInPresent();
    void BeforePresent(IDXGISwapChain* swap, UINT& sync, UINT& flags)
    {
        if (flags & DXGI_PRESENT_TEST) return;
        g_presentThread = GetCurrentThreadId();
        if (g_unload) SwitchModulesOff(), ReleaseInPresent();
        Watchdog::Beat();
#ifdef CLAWZ_DEV
        static ULONGLONG lastFrame = 0; // short freezes, the watchdog only knows the long ones
        if (const ULONGLONG now = GetTickCount64(); swap == g_swap)
        {
            if (lastFrame && now - lastFrame > 250) Log("hitch: %llu ms without a frame", now - lastFrame);
            lastFrame = now;
        }
#endif
        RenderFrame(swap);
        if (swap == g_swap) World11::EndFrame((State::motionBlur > 0.f || SaturateWorld()) && !g_unload);
        ApplyFrameLatency(swap);
        static int logged = -1; // the game's own sync interval, 100 = module off
        if (const int now = State::vsyncOff ? static_cast<int>(sync) : 100; now != logged && swap == g_swap)
        {
            if (now != 100) Log("present: unlocked, the game asked for sync %u, flags %X", sync, flags);
            logged = now;
        }
        if (swap == g_swap)
        {
            float cap = State::vsyncOff ? State::fpsLimit.load() : 0.f;
            if (const float pause = PauseLimit::fps; pause > 0.f && UiTree::PauseScreenOpen() && !Menu::IsOpen() && !g_unload && PauseLimit::Away(g_hwnd)) cap = cap > 0.f ? std::min(cap, pause) : pause;
            LimitFrameRate(cap);
        }
        if (!State::vsyncOff) return;
        sync = 0;
        if (TearingAllowed(swap)) flags |= DXGI_PRESENT_ALLOW_TEARING;
        else AskForTearing(swap);
    }

    HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* swap, UINT sync, UINT flags)
    {
        BeforePresent(swap, sync, flags);
        HRESULT hr = oPresent(swap, sync, flags);
        if (hr == DXGI_ERROR_INVALID_CALL && (flags & DXGI_PRESENT_ALLOW_TEARING))
        {
            g_tearing = false; // e.g. exclusive fullscreen: no tearing flag allowed
            hr = oPresent(swap, sync, flags & ~DXGI_PRESENT_ALLOW_TEARING);
        }
        return hr;
    }

    HRESULT STDMETHODCALLTYPE hkPresent1(IDXGISwapChain1* swap, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params)
    {
        BeforePresent(swap, sync, flags);
        HRESULT hr = oPresent1(swap, sync, flags, params);
        if (hr == DXGI_ERROR_INVALID_CALL && (flags & DXGI_PRESENT_ALLOW_TEARING))
        {
            g_tearing = false;
            hr = oPresent1(swap, sync, flags & ~DXGI_PRESENT_ALLOW_TEARING, params);
        }
        return hr;
    }

    // Unlock FPS, the part the game leaves out: its swap chain doesn't allow tearing, and in a window about as big as the monitor
    // Windows then gives its three buffers back at the pace of the refresh: 120 FPS on a 60 Hz monitor with sync 0 (measured with a
    // test window, tearing: 2177). The flag can only be set when a chain is made. So the game is sent through its own resize
    // once (it finds another size than its last one): there it has waited for the GPU and let go of the buffers, and takes
    // everything from the chain in its renderer again. In place of the resize the chain is replaced by one with the flag.
    struct GameChain { IDXGISwapChain** swap; HANDLE* waitable; UINT *flags, *width; };
    bool FindGameChain(GameChain& c)
    {
#ifdef CLAWZ_HOST
        static const auto host = reinterpret_cast<void (*)(void*)>(GetProcAddress(GetModuleHandleW(nullptr), "HostChain"));
        host(&c);
        return true;
#else
        uintptr_t r = 0, swap = 0;
        if (!g_d3d12)
        {
            if (!Game::Read(Game::Base() + Off::kRenderer11, r) || !r || !Game::Read(r + Off::kRenderer11Swap, swap)) return false;
            c = {reinterpret_cast<IDXGISwapChain**>(r + Off::kRenderer11Swap), nullptr, reinterpret_cast<UINT*>(Game::Base() + Off::kRenderer11SwapFlags),
                 reinterpret_cast<UINT*>(r + Off::kRenderer11Resolution)};
            return true;
        }
        if (!Game::Read(Game::Base() + Off::kRenderer, r) || !r || !Game::Read(r + Off::kRendererSwap, swap)) return false;
        c = {reinterpret_cast<IDXGISwapChain**>(r + Off::kRendererSwap), reinterpret_cast<HANDLE*>(r + Off::kRendererWaitable), reinterpret_cast<UINT*>(r + Off::kRendererSwapFlags),
             reinterpret_cast<UINT*>(r + Off::kRendererResolution)};
        return true;
#endif
    }
    // What the game's next resizes pass; they fail when it doesn't match the chain. D3D11: a constant in its code, which
    // therefore stays right when the client is unloaded.
    bool SetGameFlags(const GameChain& c, UINT flags)
    {
        DWORD old = 0;
        if (!g_d3d12 && !VirtualProtect(c.flags, sizeof(UINT), PAGE_EXECUTE_READWRITE, &old)) return false;
        *c.flags = flags;
        if (!g_d3d12) VirtualProtect(c.flags, sizeof(UINT), old, &old), FlushInstructionCache(GetCurrentProcess(), c.flags, sizeof(UINT));
        return true;
    }
    IDXGISwapChain* g_replace = nullptr;      // the chain to replace at its next resize
    IDXGISwapChain* g_replaceTried = nullptr; // compared only: once per chain

    // Present thread, once the game's VSync is off.
    void AskForTearing(IDXGISwapChain* swap)
    {
        if (swap != g_swap || swap == g_replaceTried) return;
        g_replaceTried = swap;
        GameChain c;
        DXGI_SWAP_CHAIN_DESC d{};
        BOOL full = FALSE, can = FALSE;
        IDXGIFactory5* factory = nullptr;
        if (SUCCEEDED(swap->GetParent(IID_PPV_ARGS(&factory))))
        {
            if (FAILED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &can, sizeof can))) can = FALSE;
            factory->Release();
        }
        swap->GetFullscreenState(&full, nullptr);
        if (!can || full || FAILED(swap->GetDesc(&d)) || !FindGameChain(c) || *c.swap != swap || *c.flags != d.Flags)
            return Log("present: the swap chain stays without tearing (supported %d, fullscreen %d)", can, full);
        g_replace = swap;
        *c.width ^= 1;
    }

    // In the game's resize, nothing of ours holds the chain any more. False = nothing was changed. queue: D3D11 = the device.
    bool ReplaceChain(IDXGISwapChain3* swap, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags, IUnknown* queue)
    {
        GameChain c;
        IDXGISwapChain1* old = swap;
        DXGI_SWAP_CHAIN_DESC1 d{};
        DXGI_SWAP_CHAIN_FULLSCREEN_DESC full{};
        HWND hwnd = nullptr;
        IDXGIFactory2* factory = nullptr;
        if (!oCreateForHwnd || !queue || !FindGameChain(c) || *c.swap != swap || FAILED(old->GetDesc1(&d)) || FAILED(old->GetHwnd(&hwnd)) || FAILED(old->GetFullscreenDesc(&full)) ||
            FAILED(old->GetParent(IID_PPV_ARGS(&factory))))
            return false;
        old->AddRef();
        const ULONG others = old->Release() - 1;
        if (others) return factory->Release(), Log("present: the swap chain stays without tearing, %lu others hold it", others), false;
        UINT latency = 0;
        const bool waits = (d.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0;
        if (waits) swap->GetMaximumFrameLatency(&latency);
        d.Width = w, d.Height = h, d.BufferCount = count ? count : d.BufferCount, d.Format = fmt == DXGI_FORMAT_UNKNOWN ? d.Format : fmt;
        old->Release(); // Windows allows one chain per window
        if (!g_d3d12) g_context->Flush(); // D3D11 lets go of it only then
        IDXGISwapChain1* made = nullptr;
        HRESULT hr = E_FAIL;
        for (const UINT extra : {UINT(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING), 0u})
        {
            d.Flags = flags | extra;
            hr = oCreateForHwnd(factory, queue, hwnd, &d, &full, nullptr, &made);
            Log("present: swap chain made again, %ux%u flags %X -> %08lX", w, h, d.Flags, hr);
            if (SUCCEEDED(hr)) break;
        }
        factory->Release();
        IDXGISwapChain4* now = nullptr;
        if (made && FAILED(made->QueryInterface(IID_PPV_ARGS(&now)))) now = nullptr;
        if (now) made->Release();
        *c.swap = now ? now : static_cast<IDXGISwapChain*>(made);
        if (!made) return true; // the game goes on without a picture; the log says why
        if (!SetGameFlags(c, d.Flags)) Log("present: the game's resize flags could not be changed (%lu)", GetLastError());
        if (waits && now && c.waitable)
        {
            now->SetMaximumFrameLatency(latency);
            const HANDLE before = *c.waitable;
            *c.waitable = now->GetFrameLatencyWaitableObject();
            if (before && before != INVALID_HANDLE_VALUE) CloseHandle(before);
        }
        g_replaceTried = *c.swap;
        return true;
    }

    HRESULT STDMETHODCALLTYPE hkResizeBuffers(IDXGISwapChain* swap, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags)
    {
        ReleaseBuffers();
        if (!g_d3d12 && g_replace && std::exchange(g_replace, nullptr) == swap && g_swap == swap)
        {
            IDXGISwapChain3* swap3 = nullptr;
            if (SUCCEEDED(swap->QueryInterface(IID_PPV_ARGS(&swap3))))
            {
                swap3->Release(); // the game's reference keeps it
                ForgetSwapChain();
                if (ReplaceChain(swap3, count, w, h, fmt, flags, g_device)) return S_OK;
            }
        }
        return oResizeBuffers(swap, count, w, h, fmt, flags);
    }

    HRESULT STDMETHODCALLTYPE hkResizeBuffers1(IDXGISwapChain3* swap, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags,
                                               const UINT* mask, IUnknown* const* queues)
    {
        ReleaseBuffers();
        if (g_replace && std::exchange(g_replace, nullptr) == swap)
        {
            if (g_swap == swap)
            {
                IUnknown* const queue = queues ? queues[0] : nullptr;
                ForgetSwapChain();
                if (ReplaceChain(swap, count, w, h, fmt, flags, queue)) return S_OK;
            }
        }
        return oResizeBuffers1(swap, count, w, h, fmt, flags, mask, queues);
    }

    HRESULT STDMETHODCALLTYPE hkCreateForHwnd(IDXGIFactory2* factory, IUnknown* device, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
                                              const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* full, IDXGIOutput* output, IDXGISwapChain1** out)
    {
        if (g_swap && hwnd == g_hwnd) ForgetSwapChain();
        g_replace = g_replaceTried = nullptr; // the new chain can get the old one's address
        if (GameChain c; hwnd == g_hwnd && !g_d3d12 && desc && FindGameChain(c) && *c.flags != desc->Flags) SetGameFlags(c, desc->Flags);
        const HRESULT hr = oCreateForHwnd(factory, device, hwnd, desc, full, output, out);
        Log("renderer: the game created a swap chain, %ux%u flags %X -> %08lX", desc ? desc->Width : 0, desc ? desc->Height : 0, desc ? desc->Flags : 0, hr);
        return hr;
    }

    void STDMETHODCALLTYPE hkExecute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists)
    {
        if (!g_queue && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT)
        {
            queue->AddRef(); // kept for the D3D11On12 device
            g_queue = queue;
        }
        // Submitted on the Present thread, so the current back buffer index is this frame's.
        if (queue == g_queue && g_swap3 && GetCurrentThreadId() == g_presentThread && !g_unload) return Depth12::Execute(queue, count, lists, g_swap3->GetCurrentBackBufferIndex(), oExecute);
        Depth12::Forget(count, lists);
        oExecute(queue, count, lists);
    }

    // Throwaway devices to read the DXGI swap chain and D3D12 command queue vtables (shared with the game's).
    bool FindFunctions()
    {
        bool ok = false;
        ID3D11Device* dev = nullptr;
        ID3D11DeviceContext* ctx = nullptr;
        if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                        D3D11_SDK_VERSION, &dev, nullptr, &ctx)))
        {
            IDXGIDevice* dxgiDev = nullptr;
            IDXGIAdapter* adapter = nullptr;
            IDXGIFactory2* factory = nullptr;
            IDXGISwapChain1* swap = nullptr;
            if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgiDev))) && SUCCEEDED(dxgiDev->GetAdapter(&adapter)) &&
                SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))))
            {
                DXGI_SWAP_CHAIN_DESC1 desc = {};
                desc.Width = desc.Height = 8;
                desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                desc.SampleDesc.Count = 1;
                desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                desc.BufferCount = 2;
                desc.Scaling = DXGI_SCALING_STRETCH;
                desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
                if (SUCCEEDED(factory->CreateSwapChainForComposition(dev, &desc, nullptr, &swap)))
                {
                    void** vt = *reinterpret_cast<void***>(swap);
                    g_targets[0] = vt[8];  // Present
                    g_targets[1] = vt[13]; // ResizeBuffers
                    g_targets[2] = vt[22]; // Present1
                    g_targets[3] = vt[39]; // IDXGISwapChain3::ResizeBuffers1
                    ok = true;
                    swap->Release();
                    g_targets[5] = (*reinterpret_cast<void***>(factory))[15]; // CreateSwapChainForHwnd
                }
            }
            if (factory) factory->Release();
            if (adapter) adapter->Release();
            if (dxgiDev) dxgiDev->Release();
            ctx->Release();
            dev->Release();
        }
        // Missing or broken in some Windows; the game runs on D3D11 there, so no message box about it either.
        DWORD errorMode = 0;
        SetThreadErrorMode(SEM_FAILCRITICALERRORS, &errorMode);
        const HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
        const DWORD error = d3d12 ? 0 : GetLastError();
        SetThreadErrorMode(errorMode, nullptr);
        const auto createDevice = d3d12 ? reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
        if (!createDevice) Log("renderer: no d3d12.dll (error %lu)", error);
        ID3D12Device* dev12 = nullptr;
        if (createDevice && SUCCEEDED(createDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev12))))
        {
            D3D12_COMMAND_QUEUE_DESC qd = {};
            qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            ID3D12CommandQueue* q = nullptr;
            if (SUCCEEDED(dev12->CreateCommandQueue(&qd, IID_PPV_ARGS(&q))))
            {
                g_targets[4] = (*reinterpret_cast<void***>(q))[10]; // ExecuteCommandLists
                q->Release();
            }
            Depth12::Install(dev12);
            dev12->Release();
        }
        Log("renderer: swap chain functions %s, ExecuteCommandLists %s", ok ? "found" : "MISSING", g_targets[4] ? "found" : "MISSING");
        return ok;
    }

    // Everything of ours on the graphics device. A D3D11 game's context is its render thread's alone: calls from another thread at the
    // same time hang both in the driver (seen in 1.26.71 when the client was replaced). So there it runs in the game's Present.
    void ReleaseGraphics()
    {
        if (std::exchange(g_released, true)) return;
        if (g_ready)
        {
            MotionBlur::Release();
            Depth12::Shutdown();
            World11::Release();
            if (g_flat) g_flat->Release();
            Backdrop::Release();
            Doll::Release();
            Icons::Release();
            ImGui_ImplDX11_Shutdown();
            ImGui::DestroyContext();
        }
        ReleaseBuffers();
        if (g_swap3) g_swap3->Release();
        if (g_on12) g_on12->Release();
        if (g_ownState) g_ownState->Release();
        if (g_context1) g_context1->Release();
        if (g_context) g_context->Release();
        if (g_device) g_device->Release();
        if (g_device12) g_device12->Release();
        g_swap3 = nullptr, g_on12 = nullptr, g_ownState = nullptr, g_context1 = nullptr, g_context = nullptr, g_device = nullptr, g_device12 = nullptr, g_flat = nullptr;
        g_ready = false;
    }
    // Present thread / our own; the one that takes it does it.
    void ReleaseInPresent()
    {
        int asked = 1;
        if (!g_releaseState.compare_exchange_strong(asked, 2)) return;
        ReleaseGraphics();
        SetEvent(g_graphicsOff);
    }
    void AskForRelease()
    {
        if (g_d3d12 || !g_context) return; // drawing through D3D11On12 the context is ours
        g_releaseState = 1;
        if (WaitForSingleObject(g_graphicsOff, 2000) == WAIT_OBJECT_0) return;
        int asked = 1; // no frame for 2 s: the game isn't using it
        if (!g_releaseState.compare_exchange_strong(asked, 0)) WaitForSingleObject(g_graphicsOff, INFINITE);
    }

    DWORD WINAPI MainThread(LPVOID)
    {
        Log("---- " CLIENT_NAME " v" CLAWZ_VERSION " (Bedrock " CLIENT_VERSION ") loaded ----");
#ifndef CLAWZ_HOST // the test host (tools/hosttest.cpp) isn't the game
        if (!Build::Supported())
        {
            Log("not Minecraft " CLIENT_BUILD ": nothing hooked, unloading");
            MessageBoxW(nullptr, L"This client is only for Minecraft Bedrock " CLAWZ_WIDE(CLIENT_BUILD) L".\nThe running game is another version, so nothing was changed.",
                        L"Clawz", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST);
            FreeLibraryAndExitThread(g_module, 1);
        }
#endif
        if (MH_Initialize() != MH_OK || !FindFunctions()) FreeLibraryAndExitThread(g_module, 1);
        Game::Init();
        Modules::Init(); // logs each module's status
        MH_CreateHook(g_targets[0], &hkPresent, reinterpret_cast<void**>(&oPresent));
        MH_CreateHook(g_targets[1], &hkResizeBuffers, reinterpret_cast<void**>(&oResizeBuffers));
        MH_CreateHook(g_targets[2], &hkPresent1, reinterpret_cast<void**>(&oPresent1));
        if (g_targets[3]) MH_CreateHook(g_targets[3], &hkResizeBuffers1, reinterpret_cast<void**>(&oResizeBuffers1));
        if (g_targets[5]) MH_CreateHook(g_targets[5], &hkCreateForHwnd, reinterpret_cast<void**>(&oCreateForHwnd));
        if (g_targets[4]) MH_CreateHook(g_targets[4], &hkExecute, reinterpret_cast<void**>(&oExecute));
        MH_EnableHook(MH_ALL_HOOKS);
        Log("hooks installed");
        Watchdog::Start();
        Discord::Start();
#ifdef CLAWZ_DEV
        Lag::Start();
#endif

        // The injector asks a running copy to unload by creating clawz.unload in the data folder.
        const std::wstring unloadFlag = Paths::DirW() + L"clawz.unload";
        while (!g_unload)
        {
            GameInputHooks::TryInstall(); // returns at once when installed
            if (GetFileAttributesW(unloadFlag.c_str()) != INVALID_FILE_ATTRIBUTES) g_unload = true;
            Sleep(100);
        }
        Log("unloading");
        // No frame for 2 s (minimised, frozen, never presented): nothing else will do it.
        if (!g_presentThread || WaitForSingleObject(g_modulesOff, 2000) != WAIT_OBJECT_0) SwitchModulesOff();
        WaitForSingleObject(g_modulesOff, INFINITE);
        UiTree::WaitHudRestored();
        Discord::Shutdown();
#ifdef CLAWZ_DEV
        Lag::Shutdown();
#endif
        Watchdog::Shutdown();
        Game::Shutdown();
        Platform::Uninstall();
        AskForRelease();
        MH_DisableHook(MH_ALL_HOOKS);
        Sleep(250); // let any in-flight Present / window message leave our code

        Modules::Shutdown();
        Sleep(100);
        ReleaseGraphics();
        if (ID3D12CommandQueue* q = g_queue) q->Release();
        MH_Uninitialize();
        FreeLibraryAndExitThread(g_module, 0);
    }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_module = module;
        DisableThreadLibraryCalls(module);
        if (HANDLE t = CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
