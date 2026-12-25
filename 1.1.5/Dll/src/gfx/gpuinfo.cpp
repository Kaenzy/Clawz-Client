#include "gpuinfo.h"
#include <dxgi.h>

void Log(const char* fmt, ...);

namespace
{
    std::wstring s_game, s_stronger;
}

namespace GpuInfo
{
    void Check(ID3D11Device* device)
    {
        IDXGIDevice* dxgi = nullptr;
        IDXGIAdapter* adapter = nullptr;
        IDXGIFactory1* factory = nullptr;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))))
        {
            DXGI_ADAPTER_DESC game{};
            adapter->GetDesc(&game);
            s_game = game.Description;
            Log("gpu: game renders on %ls (%llu MB dedicated), feature level 0x%x", game.Description,
                static_cast<unsigned long long>(game.DedicatedVideoMemory >> 20), device->GetFeatureLevel());
            IDXGIAdapter1* other = nullptr;
            for (UINT i = 0; factory->EnumAdapters1(i, &other) != DXGI_ERROR_NOT_FOUND; ++i)
            {
                DXGI_ADAPTER_DESC1 d{};
                other->GetDesc1(&d);
                other->Release();
                if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
                const bool same = d.AdapterLuid.LowPart == game.AdapterLuid.LowPart && d.AdapterLuid.HighPart == game.AdapterLuid.HighPart;
                Log("gpu:   adapter %u: %ls (%llu MB dedicated)%s", i, d.Description, static_cast<unsigned long long>(d.DedicatedVideoMemory >> 20),
                    same ? " <- game" : "");
                // Built-in GPUs report little or no dedicated memory; a discrete one has at least 1 GB more.
                if (!same && d.DedicatedVideoMemory > game.DedicatedVideoMemory + (1ull << 30) && s_stronger.empty()) s_stronger = d.Description;
            }
            if (!s_stronger.empty()) Log("gpu: a stronger GPU (%ls) is not used by the game", s_stronger.c_str());
        }
        if (factory) factory->Release();
        if (adapter) adapter->Release();
        if (dxgi) dxgi->Release();
    }

    const std::wstring& Game() { return s_game; }
    const std::wstring& Stronger() { return s_stronger; }
}
