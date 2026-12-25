#pragma once

namespace Input
{
    void RecordClick(int button); // 0 = left, 1 = right; any thread
    int Cps(int button);          // clicks in the last second
    unsigned Clicks(int button);  // clicks since load (a change = a new click)
    // Modules that show mouse buttons / clicks turn the game-side mouse tracking on while enabled.
    void WantMouse(const void* who, bool on);
}
