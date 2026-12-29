#pragma once
// State shared between input.cpp (window + render thread) and menu.cpp (render thread).
#include <atomic>

namespace State
{
    // The thread that presents = the game's main thread. ImGui and the game's own functions are only called there.
    inline std::atomic<unsigned long> presentThread = 0;
    inline std::atomic<bool> open = false;
    inline std::atomic<int> menuKey = 0xA1; // VK_RSHIFT
    inline std::atomic<bool> bindingKey = false;
    inline std::atomic<bool> textInput = false; // ImGui wants text (search box focused)
    inline std::atomic<bool> closeRequested = false; // menu close button
    inline std::atomic<bool> fullscreenKey = false;  // Fullscreen module on: F11 toggles fullscreen
    inline std::atomic<bool> escapeInMenu = false;   // Esc closes something inside the menu (module window) instead of the menu
    // Menu size: the panel is drawn at its design size and scaled around its centre; mouse positions
    // are mapped back into the unscaled space (input.cpp).
    inline std::atomic<float> menuScale = 1.f, menuCenterX = 0.f, menuCenterY = 0.f;
    // In-world the game hides the cursor and reads relative mouse deltas, so the menu drives
    // its own cursor from those deltas instead of absolute positions.
    inline std::atomic<bool> virtualCursor = false;
    // The game's cursor is hidden (in-world) while the menu is open: draw our own at the real position.
    inline std::atomic<bool> drawCursor = false;
    // Windows reports its own cursor as visible (it comes back after Win / alt-tab while the menu is
    // open in-world): then ours isn't drawn, or there are two.
    inline std::atomic<bool> systemCursorShown = false;

    // Live input state for HUD modules (keystrokes, CPS), updated whether or not the menu is open.
    inline std::atomic<bool> keyDown[256] = {}; // also while typing in the chat: what acts on it asks InWorldInput() too
    inline void ReleaseKeys() // the window lost the focus: releases go elsewhere from now on, a held key would stay down
    {
        for (auto& k : keyDown) k = false;
    }
    inline std::atomic<bool> mouseDown[2] = {};
    inline std::atomic<bool> trackMouse = false; // a HUD module needs mouse buttons while the menu is closed
    // Multiplier applied to the game's relative mouse movement (in-world look); Zoom lowers it.
    inline std::atomic<float> mouseScale = 1.f;
    // Motion blur: 0 = off. Camera style: blur along (blurVelX, blurVelY) in UV units.
    // Classic style: motionBlur = share of the previous image kept per 1/60 s.
    inline std::atomic<float> motionBlur = 0.f;
    inline std::atomic<int> motionBlurStyle = 0; // 0 camera, 1 hybrid, 2 cinematic (depth), 3 classic; GDK: 4 natural (depth)
    inline std::atomic<bool> blurNeedsDepth = false;
    inline std::atomic<bool> blurKeepHudSharp = true; // blur before the game's UI stage draws the HUD
    inline std::atomic<float> cameraFov = 70.f; // final world FOV from the getFov hook (degrees)
    // Camera smoothing rate per second (0 = off): Zoom's smooth camera / the Smooth Camera module.
    inline std::atomic<float> zoomSmoothing = 0.f, cinematicSmoothing = 0.f;
    // Zoom's scroll-to-zoom: while zoomScroll, mouse wheel notches (WHEEL_DELTA units, + = up) collect
    // here instead of reaching the game (no hotbar scrolling).
    inline std::atomic<bool> zoomScroll = false;
    inline std::atomic<int> zoomWheel = 0;
    // Custom Chat: the same while its history is open (scrolls it), collected in chatWheel.
    inline std::atomic<bool> chatScroll = false;
    inline std::atomic<int> chatWheel = 0;
    // Last cursor the game requested: null means in-world (crosshair visible).
    inline std::atomic<bool> gameCursorVisible = true;
    // A screen of the game with a text field may be open (chat, sign, search): the menu key belongs to it, Shift too.
    inline std::atomic<bool> gameTyping = false;

    // Keys that write or edit text.
    inline bool TypingKey(int vk)
    {
        return (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9') || (vk >= 0x60 && vk <= 0x6F) /* numpad */ || (vk >= 0xBA && vk <= 0xE2) /* OEM */ ||
               vk == 0x08 || vk == 0x09 || vk == 0x0D || vk == 0x20 /* back, tab, enter, space */ || (vk >= 0x23 && vk <= 0x28) /* end, home, arrows */ || vk == 0x2E /* delete */;
    }
    // The menu key closes the menu everywhere, but opens it only where it can't be meant for a text field of the game.
    inline bool MenuKeyWorks() { return open || !gameCursorVisible || (!gameTyping && !TypingKey(menuKey)); }
    // Unlock FPS: present without waiting for vsync, optionally capped (0 = no cap).
    inline std::atomic<bool> vsyncOff = false;
    inline std::atomic<float> fpsLimit = 0.f;
    inline std::atomic<bool> lowLatency = true;    // at most 1 frame queued ahead of the GPU
    inline std::atomic<float> fps = 0.f;           // steady FPS readout (half-second windows)
    // Aspect Ratio's "Stretch HUD": the client's HUD elements are drawn this much wider, like the game's.
    inline std::atomic<float> hudStretch = 1.f;
    // Freelook: while active, mouse look turns only the camera by this offset (degrees); the player's
    // own rotation (movement direction) stays put.
    inline std::atomic<bool> freelook = false;
    inline std::atomic<float> freelookYaw = 0.f, freelookPitch = 0.f;
    // Render profiler benchmarks (gfx/profiler.cpp): turn the camera at this many degrees per second /
    // hold forward + sprint while recording.
    inline std::atomic<float> benchYawRate = 0.f;
    inline std::atomic<void*> gameWindow = nullptr; // the game's CoreWindow HWND (renderer init)
    inline std::atomic<bool> benchForward = false;
}
