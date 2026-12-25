#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "menu.h"
#include "modules.h"
#include "corewindow.h"
#include "gamehooks.h"
#include "game.h"
#include "packs.h"
#include "config.h"
#include "blur.h"
#include "post.h"
#include "packcompile.h"
#include "chunkcapture.h"
#include "backdrop.h"
#include "state.h"
#include "world.h"
#include "icons.h"
#include "sky.h"
#include "serverlist.h"
#include "watchdog.h"
#include "profiler.h"
#include "gpuinfo.h"
#include <algorithm>
#include <cmath>
#include <vector>

std::atomic<bool> g_unload = false;

namespace
{
    using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
    using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
    using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

    PresentFn oPresent;
    Present1Fn oPresent1;
    ResizeBuffersFn oResizeBuffers;
    void* g_hookTargets[3];

    HMODULE g_module;
    HWND g_hwnd;
    WNDPROC g_origWndProc;
    ID3D11Device* g_device;
    ID3D11DeviceContext* g_context;
    ID3D11RenderTargetView* g_rtv;
    float g_width, g_height;
    bool g_ready;
    LARGE_INTEGER g_freq, g_lastTime;
    thread_local bool t_inPresent;

    // Bedrock is a UWP app: its swap chain targets a CoreWindow, which is either top-level
    // (fullscreen) or a child of ApplicationFrameWindow (windowed, frame owned by another process).
    HWND FindGameWindow()
    {
        DWORD pid = GetCurrentProcessId();
        auto ours = [&](HWND h) { DWORD p = 0; GetWindowThreadProcessId(h, &p); return p == pid; };
        for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, L"Windows.UI.Core.CoreWindow", nullptr));)
            if (ours(h)) return h;
        for (HWND f = nullptr; (f = FindWindowExW(nullptr, f, L"ApplicationFrameWindow", nullptr));)
            for (HWND h = nullptr; (h = FindWindowExW(f, h, L"Windows.UI.Core.CoreWindow", nullptr));)
                if (ours(h)) return h;
        return nullptr;
    }

    UINT g_msgRegister, g_msgUnregister;

    LRESULT CALLBACK HookedWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        // Runs on the game's UI thread, which owns the CoreWindow.
        if (msg == g_msgRegister) { CoreWindowInput::Register(hwnd); return 0; }
        if (msg == CoreWindowInput::MenuModeMessage()) { CoreWindowInput::ApplyMenuMode(wp != 0); return 0; }
        if (msg == CoreWindowInput::FullscreenMessage()) { CoreWindowInput::ToggleFullscreen(); return 0; }
        if (msg == CoreWindowInput::CursorPollMessage()) { CoreWindowInput::PollCursor(); return 0; }
        if (msg == g_msgUnregister) { CoreWindowInput::Unregister(); return 0; }
        if (Menu::HandleMessage(hwnd, msg, wp, lp))
            return msg == WM_INPUT ? DefWindowProcW(hwnd, msg, wp, lp) : 0; // WM_INPUT needs DefWindowProc cleanup
        return CallWindowProcW(g_origWndProc, hwnd, msg, wp, lp);
    }

    bool InitRenderer(IDXGISwapChain* swap)
    {
        g_hwnd = FindGameWindow();
        if (!g_hwnd) return false;
        State::gameWindow = g_hwnd;
        if (FAILED(swap->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&g_device)))) return false;
        g_device->GetImmediateContext(&g_context);

        ImGui::CreateContext();
        Menu::Init();
        ImGui_ImplDX11_Init(g_device, g_context);
        Icons::Init(g_device, g_context);
        Sky::Init(g_device, g_context);
        QueryPerformanceFrequency(&g_freq);
        QueryPerformanceCounter(&g_lastTime);

        g_msgRegister = RegisterWindowMessageW(L"Clawz.RegisterInput");
        g_msgUnregister = RegisterWindowMessageW(L"Clawz.UnregisterInput");
        g_origWndProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HookedWndProc)));
        PostMessageW(g_hwnd, g_msgRegister, 0, 0);
        RECT rc;
        GetClientRect(g_hwnd, &rc);
        Log("renderer: hwnd=%p parent=%p client=%ldx%ld wndproc hook=%s", g_hwnd, GetParent(g_hwnd), rc.right, rc.bottom,
            g_origWndProc ? "ok" : "FAILED");
        return true;
    }

    bool CreateRenderTarget(IDXGISwapChain* swap)
    {
        ID3D11Texture2D* back = nullptr;
        if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
        D3D11_TEXTURE2D_DESC desc;
        back->GetDesc(&desc);
        g_width = static_cast<float>(desc.Width);
        g_height = static_cast<float>(desc.Height);

        D3D11_RENDER_TARGET_VIEW_DESC rtv = {};
        rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rtv.Format = desc.Format;
        if (desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS) rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS) rtv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        HRESULT hr = g_device->CreateRenderTargetView(back, &rtv, &g_rtv);
        back->Release();
        return SUCCEEDED(hr);
    }

    IDXGISwapChain* g_swap = nullptr; // the game's swap chain, seen by Present
    float g_lastDt = 1.f / 60.f;
    std::atomic<bool> g_blurApplied = false;

    // Debug aid: creating "clawz.shot" in the AppContainer temp dir saves the next frame (before the
    // client UI) as clawz-shot.bmp next to it. Dev builds only (build.bat dev).
#ifndef CLAWZ_DEV
    void SaveScreenshotIfRequested(IDXGISwapChain*) {}
#else
    ID3D11Texture2D* CopyBackBuffer(IDXGISwapChain* swap) // to a readable staging texture
    {
        ID3D11Texture2D *back = nullptr, *staging = nullptr;
        if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return nullptr;
        D3D11_TEXTURE2D_DESC desc;
        back->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        if (SUCCEEDED(g_device->CreateTexture2D(&desc, nullptr, &staging))) g_context->CopyResource(staging, back);
        back->Release();
        return staging;
    }

    bool WriteBmp(ID3D11Texture2D* staging, const wchar_t* path)
    {
        D3D11_TEXTURE2D_DESC desc;
        staging->GetDesc(&desc);
        D3D11_MAPPED_SUBRESOURCE map;
        if (FAILED(g_context->Map(staging, 0, D3D11_MAP_READ, 0, &map))) return false;
        const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
        const DWORD rowBytes = desc.Width * 3, pad = (4 - rowBytes % 4) % 4, size = (rowBytes + pad) * desc.Height;
        BITMAPFILEHEADER fh = {0x4D42, 54 + size, 0, 0, 54};
        BITMAPINFOHEADER ih = {sizeof ih, static_cast<LONG>(desc.Width), -static_cast<LONG>(desc.Height), 1, 24};
        HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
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
        }
        g_context->Unmap(staging, 0);
        return f != INVALID_HANDLE_VALUE;
    }

    void SaveScreenshotIfRequested(IDXGISwapChain* swap, int stage = 0)
    {
        static ULONGLONG checks[3] = {};
        auto& lastCheck = checks[stage];
        if (GetTickCount64() - lastCheck < 250) return;
        lastCheck = GetTickCount64();
        wchar_t dir[MAX_PATH], flag[MAX_PATH], out[MAX_PATH];
        GetTempPathW(MAX_PATH, dir);
        const wchar_t* name = stage == 1 ? L"native" : stage == 2 ? L"world" : L"shot";
        swprintf_s(flag, L"%sclawz.%s", dir, name);
        swprintf_s(out, L"%sclawz-%s.bmp", dir, name);
        if (GetFileAttributesW(flag) == INVALID_FILE_ATTRIBUTES) return;
        DeleteFileW(flag);
        if (ID3D11Texture2D* staging = CopyBackBuffer(swap))
        {
            D3D11_TEXTURE2D_DESC desc;
            staging->GetDesc(&desc);
            if (WriteBmp(staging, out)) Log("screenshot saved (%ux%u)", desc.Width, desc.Height);
            staging->Release();
        }
    }

    // "clawz.burst" (text = frame count, 1..24): that many consecutive frames of a stage, saved as clawz-burst-<n>.bmp.
    // Single shots can't show what changes from one frame to the next. "native" in the text = before the pack.
    void BurstCapture(IDXGISwapChain* swap, int stage)
    {
        static std::vector<ID3D11Texture2D*> frames;
        static size_t want = 0;
        static int wantStage = 2;
        static ULONGLONG lastCheck = 0;
        wchar_t dir[MAX_PATH], path[MAX_PATH];
        if (!want)
        {
            if (stage != 1 || GetTickCount64() - lastCheck < 100) return;
            lastCheck = GetTickCount64();
            GetTempPathW(MAX_PATH, dir);
            swprintf_s(path, L"%sclawz.burst", dir);
            HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (f == INVALID_HANDLE_VALUE) return;
            char text[32] = {};
            DWORD got = 0;
            ReadFile(f, text, sizeof text - 1, &got, nullptr);
            CloseHandle(f);
            DeleteFileW(path);
            want = std::clamp(atoi(text), 1, 24);
            wantStage = strstr(text, "native") ? 1 : 2;
        }
        if (stage != wantStage) return;
        if (ID3D11Texture2D* t = CopyBackBuffer(swap)) frames.push_back(t);
        float rot[2] = {}, eye[3] = {};
        if (const uintptr_t p = Game::LocalPlayer()) Game::Read(p + 0xB8, rot), Game::Read(p + 0x88, eye);
        Log("burst: frame %zu yaw %.3f pitch %.3f eye %.3f %.3f %.3f", frames.size(), rot[1], rot[0], eye[0], eye[1], eye[2]);
        if (frames.size() < want) return;
        GetTempPathW(MAX_PATH, dir);
        for (size_t i = 0; i < frames.size(); ++i)
        {
            swprintf_s(path, L"%sclawz-burst-%zu.bmp", dir, i);
            WriteBmp(frames[i], path);
            frames[i]->Release();
        }
        Log("burst: saved %zu frames", frames.size());
        frames.clear(), want = 0;
    }
#endif

    void RunMotionBlur(IDXGISwapChain* swap, float dt)
    {
        const float blur = State::motionBlur;
        if (blur <= 0.f)
        {
            MotionBlur::Reset();
            return;
        }
        switch (State::motionBlurStyle)
        {
        case 1: // hybrid: camera blur, then a light frame blend
            MotionBlur::ApplyCamera(g_device, g_context, swap, CurrentBlurParams());
            MotionBlur::ApplyClassic(g_device, g_context, swap, blur, dt);
            break;
        case 3: MotionBlur::ApplyClassic(g_device, g_context, swap, blur, dt); break;
        default: MotionBlur::ApplyCamera(g_device, g_context, swap, CurrentBlurParams()); break; // camera, cinematic
        }
    }

    // Depth terms of the world projection (WorldConstants PROJ, CPU copy): d = A + B / z.
    // Row/column layout varies, so B is the element paired with the 1 in the w row/column.
    void UpdateDepthProjection()
    {
        static uintptr_t proj = Game::FindShaderConstant("WorldConstants", "PROJ");
        uintptr_t data = 0;
        float m[16];
        if (!proj || !Game::Read(proj + 0x40, data) || !data || !Game::Read(reinterpret_cast<const void*>(data), m, sizeof m))
        {
            MotionBlur::SetDepthProjection(0.f, 0.f);
            return;
        }
        // Left-handed (w = +z): d = m22 + m32 / z. Right-handed, as the game's glm (w = -z_eye, z = distance):
        // d = -m22 + m32 / z. The w row/column holding the +-1 tells which, and the layout.
        float a = m[10], b = 0.f;
        if (std::fabs(m[11] - 1.f) < 1e-3f) b = m[14];
        else if (std::fabs(m[14] - 1.f) < 1e-3f) b = m[11];
        else if (std::fabs(m[11] + 1.f) < 1e-3f) a = -m[10], b = m[14];
        else if (std::fabs(m[14] + 1.f) < 1e-3f) a = -m[10], b = m[11];
        const bool ok = a > 0.5f && a < 1.5f && b < 0.f;
        MotionBlur::SetDepthProjection(ok ? a : 0.f, ok ? b : 0.f);
        Post::SetProjection(ok ? a : 0.f, ok ? b : 0.f, std::fabs(m[0]), std::fabs(m[5]));
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            Log("blur: projection depth terms a=%.5f b=%.5f -> %s", a, b, ok ? "ok" : "unusable (cinematic falls back to rotation)");
        }
    }

    // ClearDepthStencilView (context vtable slot 53). Frame: world depth (4x MSAA, first clear), cleared
    // again before the held item in first person, then the UI's own single-sample depth.
    using ClearDsvFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);
    ClearDsvFn oClearDsv;
    int g_depthClears = 0;
    bool g_handPass = false; // the world's depth was cleared again this frame (first person hand)
    ID3D11DepthStencilView* g_worldDsv = nullptr;  // first depth view cleared this frame = the world's
    ID3D11RenderTargetView* g_worldRtv = nullptr;  // colour target bound with it (4x MSAA, resolved to the back buffer later)
    ID3D11Resource* g_worldColor = nullptr;        // g_worldRtv's texture (compared only)

    // World shapes go into the world's own target with its depth. At the hand's depth clear nothing is
    // bound, hence the remembered target. No matching pair: straight onto the back buffer, no depth.
    void RenderWorldShapes(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* depth)
    {
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11DepthStencilView* dsv = nullptr;
        ctx->OMGetRenderTargets(1, &rtv, &dsv);
        if (!depth) depth = dsv;
        // A shader pack replaces the world image afterwards: the shapes are kept aside and composited over its result.
        World::SetDeferred(Post::PackOn());
        if (depth && depth == g_worldDsv && World::DepthMatches(g_worldRtv, depth)) World::Render(g_device, ctx, g_worldRtv, depth);
        else if (World::DepthMatches(rtv, depth)) World::Render(g_device, ctx, rtv, depth);
        else World::Render(g_device, ctx, g_rtv, nullptr);
        if (rtv) rtv->Release();
        if (dsv) dsv->Release();
    }
    void STDMETHODCALLTYPE hkClearDsv(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT flags, FLOAT depth, UINT8 stencil)
    {
        if (ctx == g_context && (flags & D3D11_CLEAR_DEPTH) && !ChunkCapture::OwnsDepthView(dsv)) // our own buffers don't count
        {
            const bool first = g_depthClears++ == 0;
            if (first)
            {
                ID3D11RenderTargetView* rtv = nullptr;
                ID3D11DepthStencilView* bound = nullptr;
                ctx->OMGetRenderTargets(1, &rtv, &bound);
                if (g_worldRtv) g_worldRtv->Release();
                if (g_worldDsv) g_worldDsv->Release();
                g_worldRtv = bound == dsv ? rtv : nullptr; // keep the references
                g_worldDsv = dsv;
                dsv->AddRef();
                if (bound) bound->Release();
                if (rtv && !g_worldRtv) rtv->Release();
                g_worldColor = nullptr;
                if (g_worldRtv)
                {
                    g_worldRtv->GetResource(&g_worldColor);
                    g_worldColor->Release();
                }
            }
            // The world's depth cleared again mid-frame (first person, before the hand): world finished.
            // (A later clear of another view is the UI's depth: never the world's.)
            if (!first && dsv == g_worldDsv)
            {
                ChunkCapture::HandPass();
                if (Post::WantsDepth())
                {
                    UpdateDepthProjection(); // still the world's projection (the hand has its own)
                    Post::CaptureWorldDepth(g_device, ctx, dsv);
                    g_handPass = true;
                }
                if (State::blurNeedsDepth)
                {
                    MotionBlur::CaptureDepth(g_device, ctx, dsv, static_cast<UINT>(g_width), static_cast<UINT>(g_height));
                    UpdateDepthProjection();
                }
                RenderWorldShapes(ctx, dsv);
            }
        }
        oClearDsv(ctx, dsv, flags, depth, stencil);
    }

    // ResolveSubresource (context vtable slot 57): the 4x MSAA world target is resolved to a single-
    // sample texture; shapes drawn after that would be lost, so draw them right before it.
    using ResolveFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, ID3D11Resource*, UINT, DXGI_FORMAT);
    ResolveFn oResolve;
    void STDMETHODCALLTYPE hkResolve(ID3D11DeviceContext* ctx, ID3D11Resource* dst, UINT dstSub, ID3D11Resource* src, UINT srcSub, DXGI_FORMAT fmt)
    {
        if (ctx == g_context && src && src == g_worldColor)
        {
            RenderWorldShapes(ctx, g_worldDsv);
            Post::CaptureWorldColor(g_device, ctx, src);
        }
        oResolve(ctx, dst, dstSub, src, srcSub, fmt);
    }

    // World layer: modules' OnWorldOverlay in a draw list of its own, rendered with the ImGui backend
    // into the back buffer before the game's UI stage, so the game's HUD and screens cover it.
    ImDrawList g_worldLayer(nullptr);
    void RenderWorldLayer()
    {
        if (!ImGui::GetCurrentContext() || !g_rtv || GetCurrentThreadId() != State::presentThread) return;
        g_worldLayer._Data = ImGui::GetDrawListSharedData();
        g_worldLayer._ResetForNewFrame();
        g_worldLayer.PushClipRect({0.f, 0.f}, {g_width, g_height});
        g_worldLayer.PushTexture(ImGui::GetIO().Fonts->TexRef);
        Modules::DrawWorldOverlay(&g_worldLayer);
        if (g_worldLayer.VtxBuffer.Size == 0) return;
        ImDrawData data;
        data.Valid = true;
        data.DisplayPos = {0.f, 0.f};
        data.DisplaySize = {g_width, g_height};
        data.FramebufferScale = {1.f, 1.f};
        data.Textures = &ImGui::GetPlatformIO().Textures; // glyphs first used here get uploaded
        data.AddDrawList(&g_worldLayer);
        ID3D11RenderTargetView* prevRtv = nullptr;
        ID3D11DepthStencilView* prevDsv = nullptr;
        g_context->OMGetRenderTargets(1, &prevRtv, &prevDsv);
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        ImGui_ImplDX11_RenderDrawData(&data);
        g_context->OMSetRenderTargets(1, &prevRtv, prevDsv);
        if (prevRtv) prevRtv->Release();
        if (prevDsv) prevDsv->Release();
    }

    // DefaultUIRendererCompositorStage::render (vtable slot 3): the world (game stage) is finished and
    // the game's HUD/screens are about to be drawn. Blurring here keeps hotbar, effects etc. sharp.
    using StageRenderFn = void(__fastcall*)(void* self, void* context);
    StageRenderFn oUiStageRender;
    void __fastcall hkUiStageRender(void* self, void* context)
    {
        Profiler::MarkWorldEnd();
        ChunkCapture::EndWorld();
        if (g_ready && g_rtv) RenderWorldShapes(g_context, nullptr); // no hand pass this frame: world target still bound
        if (g_ready && g_swap && !g_unload)
        {
            if (Post::WantsDepth() && !g_handPass) UpdateDepthProjection(); // no hand pass: PROJ is the world's
#ifdef CLAWZ_DEV
            SaveScreenshotIfRequested(g_swap, 1), BurstCapture(g_swap, 1);
#endif
            Post::ApplyPack(g_device, g_context, g_swap, g_worldDsv, g_handPass); // Java shader pack (Shaders module)
#ifdef CLAWZ_DEV
            SaveScreenshotIfRequested(g_swap, 2), BurstCapture(g_swap, 2);
#endif
            {
                bool handMs = false;
                ID3D11ShaderResourceView* hand = Post::PackHandDepth(&handMs);
                World::CompositeOverlay(g_device, g_context, g_rtv, hand, handMs); // Jump Circles, hitboxes, ... (no-op without a pack)
            }
            Post::Apply(g_device, g_context, g_swap, g_worldDsv, static_cast<float>(GetTickCount64() % 3600000) / 1000.f);
        }
        if (g_ready && g_swap && State::motionBlur > 0.f && State::blurKeepHudSharp)
        {
            if (State::blurNeedsDepth && !MotionBlur::HasDepth())
            {
                // No mid-frame clear seen: the depth buffer bound now still holds the world.
                ID3D11RenderTargetView* rtv = nullptr;
                ID3D11DepthStencilView* dsv = nullptr;
                g_context->OMGetRenderTargets(1, &rtv, &dsv);
                MotionBlur::CaptureDepth(g_device, g_context, dsv, static_cast<UINT>(g_width), static_cast<UINT>(g_height));
                UpdateDepthProjection();
                if (rtv) rtv->Release();
                if (dsv) dsv->Release();
            }
            RunMotionBlur(g_swap, g_lastDt);
            g_blurApplied = true;
        }
        if (g_ready && !g_unload) RenderWorldLayer();
        Profiler::MarkStageWorkEnd();
        oUiStageRender(self, context);
    }

    // Steady FPS readout for the HUD: frames counted over half-second windows. (ImGui's Framerate
    // averages only the last 60 frames, which at uncapped rates jumps around every frame.)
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

    void RenderFrame(IDXGISwapChain* swap)
    {
        if (t_inPresent || g_unload) return;
        t_inPresent = true;
        State::presentThread = GetCurrentThreadId();

        if (!g_ready && (g_ready = InitRenderer(swap)))
        {
            void* clearDsv = (*reinterpret_cast<void***>(g_context))[53];
            if (MH_CreateHook(clearDsv, &hkClearDsv, reinterpret_cast<void**>(&oClearDsv)) == MH_OK && MH_EnableHook(clearDsv) == MH_OK)
                Log("blur: hooked ClearDepthStencilView");
            void* resolve = (*reinterpret_cast<void***>(g_context))[57];
            if (MH_CreateHook(resolve, &hkResolve, reinterpret_cast<void**>(&oResolve)) == MH_OK && MH_EnableHook(resolve) == MH_OK)
                Log("world: hooked ResolveSubresource");
            Profiler::Install(g_device, g_context);
            GpuInfo::Check(g_device);
            ChunkCapture::Install(g_device, g_context);
        }
        if (g_ready && (g_rtv || CreateRenderTarget(swap)))
        {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            ImGuiIO& io = ImGui::GetIO();
            io.DeltaTime = std::max(static_cast<float>(now.QuadPart - g_lastTime.QuadPart) / g_freq.QuadPart, 1e-5f);
            io.DisplaySize = {g_width, g_height};
            g_lastTime = now;
            UpdateFps(now.QuadPart);

            // Motion blur: normally already applied at the start of the game's UI stage (HUD stays
            // sharp); otherwise here, on the finished frame, still before the client UI is drawn.
            g_swap = swap;
            g_lastDt = io.DeltaTime;
            if (!g_blurApplied.exchange(false)) RunMotionBlur(swap, io.DeltaTime);
            g_depthClears = 0;      // next frame starts counting depth clears again
            World::NewFrame();
            MotionBlur::NewFrame(); // and needs fresh depth
            Post::NewFrame();
            g_handPass = false;

            Menu::PollInput(g_hwnd, g_width, g_height);
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            Menu::Draw();
            ImGui::Render();
            if (ID3D11Texture2D* back = nullptr; SUCCEEDED(swap->GetBuffer(0, IID_PPV_ARGS(&back))))
            {
                Backdrop::Apply(g_device, g_context, back, g_rtv, Menu::BackdropBlur()); // frosted glass behind the menu
                back->Release();
            }

            ID3D11RenderTargetView* prevRtv = nullptr;
            ID3D11DepthStencilView* prevDsv = nullptr;
            g_context->OMGetRenderTargets(1, &prevRtv, &prevDsv);
            g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            SaveScreenshotIfRequested(swap); // debug aid, includes the client UI
            g_context->OMSetRenderTargets(1, &prevRtv, prevDsv);
            if (prevRtv) prevRtv->Release();
            if (prevDsv) prevDsv->Release();
        }

        t_inPresent = false;
    }

    // ---- Unlock FPS: the game presents with sync interval 1 (waits for vsync). Its swap chain is
    // FLIP_SEQUENTIAL (every queued frame is shown), so interval 0 alone stays locked to the refresh
    // rate; it is created with ALLOW_TEARING, and interval 0 + the tearing flag uncaps it. Windowed,
    // DWM still composes (no visible tearing); only fullscreen independent flip can tear.
    IDXGISwapChain* g_tearingSwap = nullptr;
    bool g_tearing = false;
    LONGLONG g_nextFrame = 0;

    bool TearingAllowed(IDXGISwapChain* swap)
    {
        if (swap != g_tearingSwap)
        {
            g_tearingSwap = swap;
            DXGI_SWAP_CHAIN_DESC desc{};
            g_tearing = SUCCEEDED(swap->GetDesc(&desc)) && (desc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
        }
        return g_tearing;
    }

    // Optional FPS cap: high-resolution timer for most of the wait, spin for the last ~1 ms.
    void LimitFrameRate()
    {
        const float cap = State::fpsLimit;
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
                const LONGLONG ticks100ns = (remaining - ms) * 10000000 / g_freq.QuadPart;
                LARGE_INTEGER due;
                due.QuadPart = -ticks100ns;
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

    // Low latency: let the CPU run at most one frame ahead of the GPU (D3D11 default is 3 queued frames,
    // which adds input delay and uneven frame times when the GPU is the bottleneck).
    void ApplyFrameLatency()
    {
        static UINT applied = 0;
        const UINT want = State::vsyncOff && State::lowLatency ? 1 : 3;
        if (want == applied || !g_device) return;
        IDXGIDevice1* dxgi = nullptr;
        if (SUCCEEDED(g_device->QueryInterface(IID_PPV_ARGS(&dxgi))))
        {
            if (SUCCEEDED(dxgi->SetMaximumFrameLatency(want)))
            {
                applied = want;
                Log("present: max frame latency %u", want);
            }
            dxgi->Release();
        }
    }

    // Unloading starts on the thread that draws: it switches the modules off, like the menu does. Some call the game then
    // (the shaders have the chunk meshes rebuilt). From our own thread that broke the game's table of materials while it
    // was drawing with it: the game hung in an endless list.
    std::atomic<bool> g_switchingOff = false;
    const HANDLE g_modulesOff = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    void SwitchModulesOff()
    {
        if (g_switchingOff.exchange(true)) return;
        Config::Save(); // first: it saves which modules are on
        Modules::DisableAll();
        SetEvent(g_modulesOff);
    }

    void BeforePresent(IDXGISwapChain* swap, UINT& sync, UINT& flags)
    {
        if (flags & DXGI_PRESENT_TEST) return;
        if (g_unload && GetCurrentThreadId() == State::presentThread) SwitchModulesOff();
        Watchdog::Beat();
        Profiler::MarkOverlayStart();
        RenderFrame(swap);
        ApplyFrameLatency();
        if (State::vsyncOff)
        {
            LimitFrameRate();
            sync = 0;
            if (TearingAllowed(swap)) flags |= DXGI_PRESENT_ALLOW_TEARING;
        }
        Profiler::MarkPresent();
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
        if (!(flags & DXGI_PRESENT_TEST) && !g_unload) Profiler::MarkFrameStart(), ChunkCapture::BeginFrame();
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
        if (!(flags & DXGI_PRESENT_TEST) && !g_unload) Profiler::MarkFrameStart(), ChunkCapture::BeginFrame();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE hkResizeBuffers(IDXGISwapChain* swap, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags)
    {
        if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
        if (g_worldRtv) { g_worldRtv->Release(); g_worldRtv = nullptr; }
        if (g_worldDsv) { g_worldDsv->Release(); g_worldDsv = nullptr; }
        g_worldColor = nullptr;
        g_tearingSwap = nullptr; // look again: one refused present must not leave Unlock FPS at the refresh rate for good
        return oResizeBuffers(swap, count, w, h, fmt, flags);
    }

    // Build a throwaway swap chain to read the DXGI swap chain vtable (shared by the game's swap chain).
    bool FindSwapChainFunctions()
    {
        ID3D11Device* dev = nullptr;
        ID3D11DeviceContext* ctx = nullptr;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)))
            return false;

        bool ok = false;
        IDXGIDevice* dxgiDev = nullptr;
        IDXGIAdapter* adapter = nullptr;
        IDXGIFactory2* factory = nullptr;
        IDXGISwapChain1* swap = nullptr;
        if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgiDev))) && SUCCEEDED(dxgiDev->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))))
        {
            DXGI_SWAP_CHAIN_DESC1 desc = {};
            desc.Width = 8;
            desc.Height = 8;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.Scaling = DXGI_SCALING_STRETCH;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            if (SUCCEEDED(factory->CreateSwapChainForComposition(dev, &desc, nullptr, &swap)))
            {
                void** vtable = *reinterpret_cast<void***>(swap);
                g_hookTargets[0] = vtable[8];  // Present
                g_hookTargets[1] = vtable[13]; // ResizeBuffers
                g_hookTargets[2] = vtable[22]; // Present1
                ok = true;
                swap->Release();
            }
        }
        if (factory) factory->Release();
        if (adapter) adapter->Release();
        if (dxgiDev) dxgiDev->Release();
        ctx->Release();
        dev->Release();
        return ok;
    }

    DWORD WINAPI MainThread(LPVOID)
    {
        Log("---- " CLIENT_NAME " v" CLAWZ_VERSION " loaded ----");
        if (MH_Initialize() != MH_OK || !FindSwapChainFunctions())
            FreeLibraryAndExitThread(g_module, 1);
        // Modules install game hooks, so they come after MH_Initialize and before rendering starts.
        Game::Init();
        Packs::Init();
        Modules::Init(); // logs each module's status
        World::Install();
        MH_CreateHook(g_hookTargets[0], &hkPresent, reinterpret_cast<void**>(&oPresent));
        MH_CreateHook(g_hookTargets[1], &hkResizeBuffers, reinterpret_cast<void**>(&oResizeBuffers));
        MH_CreateHook(g_hookTargets[2], &hkPresent1, reinterpret_cast<void**>(&oPresent1));
        MH_EnableHook(MH_ALL_HOOKS);
        GameHooks::Install();
        if (void** stage = Game::FindVTable(".?AVDefaultUIRendererCompositorStage@@");
            stage && MH_CreateHook(stage[3], &hkUiStageRender, reinterpret_cast<void**>(&oUiStageRender)) == MH_OK &&
            MH_EnableHook(stage[3]) == MH_OK)
            Log("blur: hooked UI compositor stage at %p (HUD stays sharp)", stage[3]);
        else
            Log("blur: UI stage hook unavailable (blur applies to the whole frame)");
        Log("hooks installed");
        Watchdog::Start();

        // The injector asks a running copy to unload by creating this file in our AppContainer temp dir.
        wchar_t unloadFlag[MAX_PATH];
        GetTempPathW(MAX_PATH, unloadFlag);
        wcscat_s(unloadFlag, L"clawz.unload");
        while (!g_unload)
        {
            if (GetFileAttributesW(unloadFlag) != INVALID_FILE_ATTRIBUTES) g_unload = true;
            Sleep(100);
        }
        Log("unloading");
        // No frame within 2 s: the game isn't drawing, nothing to get in the way of.
        if (!State::presentThread || WaitForSingleObject(g_modulesOff, 2000) != WAIT_OBJECT_0) SwitchModulesOff();
        WaitForSingleObject(g_modulesOff, INFINITE);
        Watchdog::Shutdown();

        if (g_origWndProc)
        {
            DWORD_PTR ignored;
            SendMessageTimeoutW(g_hwnd, g_msgUnregister, 0, 0, SMTO_BLOCK, 3000, &ignored);
            SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origWndProc));
        }
        MH_DisableHook(MH_ALL_HOOKS);
        Sleep(250); // let any in-flight Present / window message leave our code

        Modules::Shutdown(); // restores patched game data (e.g. the fog constant's data pointer)
        ServerList::Shutdown();
        PackRuntime::Unload();   // joins the shader compile worker
        ShaderPack::Shutdown();  // glslang process state
        Sleep(100);          // let game threads that loaded a redirected pointer finish using it
        if (g_ready)
        {
            Profiler::Release();
            ChunkCapture::Release();
            MotionBlur::Release();
            Backdrop::Release();
            Post::Release();
            PackRuntime::Release();
            World::Release();
            Icons::Release();
            Sky::Release();
            ImGui_ImplDX11_Shutdown();
            ImGui::DestroyContext();
        }
        if (g_rtv) g_rtv->Release();
        if (g_worldRtv) g_worldRtv->Release();
        if (g_worldDsv) g_worldDsv->Release();
        if (g_context) g_context->Release();
        if (g_device) g_device->Release();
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
