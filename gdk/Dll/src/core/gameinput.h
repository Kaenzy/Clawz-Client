#pragma once

// Keeps the game's GameInput mouse/keyboard readings still while the menu is open (gameinput.cpp).
namespace GameInputHooks
{
    // Needs a GameInput reading to exist (any mouse/key input since the game started): call until true.
    bool TryInstall();
    // Menu opened / closed (from Platform::RequestMenuMode): starts / ends a held interval.
    void OnMenu(bool open);
#ifdef CLAWZ_HOST
    void TestClicks(); // tools\hosttest.py clicks
#endif
}
