// Test host for the 1.1.5 client without the game: a D3D11 window that clears a colour and presents, like the game's swap
// chain (BGRA, flip model). The game's exe is mapped at its own address (sections copied, nothing of it is run) and made
// the process's main module, so the client finds its signatures, vtables and hook targets in the real code. Usage: hosttest.py.
#include <windows.h>
#include <winternl.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "user32.lib")

static bool MapGame(const wchar_t* path)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE m = f == INVALID_HANDLE_VALUE ? nullptr : CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    auto* file = m ? static_cast<const BYTE*>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0)) : nullptr;
    if (!file) return false;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(file + reinterpret_cast<const IMAGE_DOS_HEADER*>(file)->e_lfanew);
    auto* at = static_cast<BYTE*>(VirtualAlloc(reinterpret_cast<void*>(nt->OptionalHeader.ImageBase), nt->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!at) return false;
    memcpy(at, file, nt->OptionalHeader.SizeOfHeaders);
    auto* s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s)
        memcpy(at + s->VirtualAddress, file + s->PointerToRawData, min(s->SizeOfRawData, s->Misc.VirtualSize));
    // PEB.ImageBaseAddress = what GetModuleHandle(nullptr) returns.
    *reinterpret_cast<void**>(reinterpret_cast<BYTE*>(NtCurrentTeb()->ProcessEnvironmentBlock) + 0x10) = at;
    return true;
}

static LONG CALLBACK OnCrash(EXCEPTION_POINTERS* e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    HMODULE in = nullptr;
    wchar_t name[MAX_PATH] = L"game";
    void* at = e->ExceptionRecord->ExceptionAddress;
    if (GetModuleHandleExW(6, static_cast<LPCWSTR>(at), &in)) GetModuleFileNameW(in, name, MAX_PATH);
    static int s_count = 0;
    if (++s_count < 20) printf("fault at %ls+%llx\n", wcsrchr(name, L'\\') ? wcsrchr(name, L'\\') + 1 : name, (ULONG64)at - (ULONG64)in), fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4) return 2;
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"Windows.UI.Core.CoreWindow"; // what the client looks for (a UWP window)
    RegisterClassW(&wc);
    // Off-screen and never activated: it must not take the focus from whatever the user is doing.
    HWND w = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, -5000, -5000, 1920, 1000, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(w, SW_SHOWNOACTIVATE);

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return 3;
    IDXGIDevice* dxgi = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    dev->QueryInterface(&dxgi);
    dxgi->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&factory));
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = 1920, d.Height = 1000, d.Format = DXGI_FORMAT_B8G8R8A8_UNORM, d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, d.BufferCount = 2, d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    IDXGISwapChain1* swap = nullptr;
    if (FAILED(factory->CreateSwapChainForHwnd(dev, w, &d, nullptr, nullptr, &swap))) return 4;

    if (!MapGame(argv[3])) return printf("game exe not mapped: %lu\n", GetLastError()), 8;
    AddVectoredExceptionHandler(1, OnCrash);
    HMODULE client = LoadLibraryW(argv[1]);
    if (!client) return printf("client not loaded: %lu\n", GetLastError()), 5;
    const wchar_t* name = wcsrchr(argv[1], L'\\') + 1;
    const ULONGLONG limit = GetTickCount64() + 1000ull * _wtoi(argv[2]);
    int frames = 0;
    while (GetTickCount64() < limit && (frames < 100 || GetModuleHandleW(name)))
    {
        MSG m;
        for (int i = 0; i < 32 && PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE); ++i) DispatchMessageW(&m);
        ID3D11Texture2D* back = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        swap->GetBuffer(0, IID_PPV_ARGS(&back));
        dev->CreateRenderTargetView(back, nullptr, &rtv);
        const float sky[4] = {0.35f, 0.55f, 0.8f, 1.f};
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->ClearRenderTargetView(rtv, sky);
        rtv->Release();
        back->Release();
        if (FAILED(swap->Present(1, 0))) return 6;
        ++frames;
    }
    printf("frames %d, client %s\n", frames, GetModuleHandleW(name) ? "STILL LOADED" : "unloaded");
    return GetModuleHandleW(name) ? 7 : 0;
}
