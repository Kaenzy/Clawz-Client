#pragma once
#include <atomic>

// The DirectX version the game draws with. It decides while it starts, before the client is in it: this only keeps the wish,
// "directx=11" or "directx=12" in %LOCALAPPDATA%\Clawz\launcher.cfg (no line = what the game takes by itself), and the launcher starts
// the game that way (shared\Launcher\DirectX.cs). Its settings have the same choice.
namespace GraphicsApi
{
    inline std::atomic<bool> on11 = false; // what the game draws with now
    int Next(); // 0 = default, 11, 12
    void SetNext(int version);
}
