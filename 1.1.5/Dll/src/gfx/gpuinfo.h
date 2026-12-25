#pragma once
#include <d3d11.h>
#include <string>

// Which GPU the game renders on. Windows can run Minecraft on a laptop's built-in GPU while a much faster one
// sits idle (the per-app setting in Settings > System > Display > Graphics decides); shader packs then crawl.
namespace GpuInfo
{
    void Check(ID3D11Device* device); // once, with the game's device: logs every adapter
    const std::wstring& Game();        // the game's GPU ("" before Check)
    const std::wstring& Stronger();    // a GPU with clearly more dedicated memory than the game's, or ""
}
