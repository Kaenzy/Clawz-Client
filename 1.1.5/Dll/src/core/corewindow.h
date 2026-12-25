#pragma once
#include <cstdint>

#include <windows.h>

namespace CoreWindowInput
{
    bool Register(HWND hwnd);       // UI thread only
    void Unregister();              // UI thread only
    void RequestMenuMode(bool open); // any thread: queues ApplyMenuMode on the UI thread
    void ApplyMenuMode(bool open);  // UI thread only
    UINT MenuModeMessage();
    bool RequestFullscreenToggle(); // any thread: queues ToggleFullscreen on the UI thread
    void ToggleFullscreen();        // UI thread only (ApplicationView is per view/thread)
    UINT FullscreenMessage();
    // Real cursor position via CoreWindow.PointerPosition (read on the UI thread on request).
    void RequestCursorPoll();     // any thread
    void PollCursor();            // UI thread only
    UINT CursorPollMessage();
    bool CursorPosition(float& x, float& y); // latest result in client pixels; false if none yet
    float DipScale(); // client pixels per DIP, captured on the UI thread
}

namespace Input
{
    // Feed a key from any source; returns true when the game should not see it.
    bool Key(int vk, bool down, bool repeat);
    // Feed a typed character; returns true when it was consumed by the menu.
    bool Char(int c);
    // Feed pointer state in client pixels.
    // frame = the pointer frame id (0 = unknown): copies of an older frame are ignored.
    // source: 1 CoreWindow events, 2 the game's input handlers (0 / 3 = window messages, internal)
    bool Pointer(float x, float y, bool left, bool right, bool middle, uint32_t frame, int source); // false = duplicate, ignored
    bool NewPointerFrame(uint32_t frame);
    void MouseDelta(int dx, int dy); // relative movement (in-world)
    void Wheel(float delta, uint32_t frame = 0); // frame: one notch seen by several sources counts once
}
