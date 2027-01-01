#pragma once
#include <windows.h>

// Win32 window + cursor for the GDK game (1.26): a normal HWND (no CoreWindow), keyboard as window
// messages / raw input, mouse look from raw input (WM_INPUT) while the game clips and hides the cursor
// (ClipCursor + ShowCursor). While the menu is open the game's cursor calls are held back (and replayed
// on close), the cursor is freed and shown, and its input messages are swallowed (input.cpp).
namespace Platform
{
    HWND FindGameWindow();
    bool Install(HWND hwnd); // subclass the window + hook the user32 cursor calls (after MH_Initialize)
    void Follow(HWND hwnd);  // the game replaced its window
    void Uninstall();        // puts the window procedure back (MinHook hooks go with MH_ALL_HOOKS)
    void RequestMenuMode(bool open); // any thread: applied on the window thread
    HWND Window();
    void SetCenterMouse(bool on); // a screen the game opens starts with the mouse in the middle
#ifdef CLAWZ_HOST
    void TestGrab(bool grabbed); // as if the game took / let go of the mouse
#endif
    void SetNoPause(bool on); // debug: hide focus loss from the game (it pauses singleplayer on it)
}
