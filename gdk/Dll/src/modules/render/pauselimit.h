#pragma once
#include <atomic>
#include <windows.h>

// Pause FPS Limit: read by dllmain's Present hook. 0 = off.
namespace PauseLimit
{
    inline std::atomic<float> fps = 0.f, wait = 10.f; // wait = seconds without input
    bool Away(HWND game);                             // Present thread, while the game is paused: is nobody at it?
    inline std::atomic<unsigned long long> pretendInput = 0; // clawz.page "pausetest:2": the game is in front, the last input was then
}
