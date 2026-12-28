#pragma once

// Keeps the game's GameInput mouse/keyboard readings still while the menu is open (gameinput.cpp).
namespace GameInputHooks
{
    // Needs a GameInput reading to exist (any mouse/key input since the game started): call until true.
    bool TryInstall();
    // Menu opened / closed (from Platform::RequestMenuMode): starts / ends a held interval.
    void OnMenu(bool open);
    // The game's window came to the front / another one did. GameInput reports the mouse in both cases: what is done in
    // other windows must not count here. Any thread, repeated calls are fine.
    void OnFocus(bool focused);
#ifdef CLAWZ_HOST
    void TestClicks(); // tools\hosttest.py clicks
#endif
}
