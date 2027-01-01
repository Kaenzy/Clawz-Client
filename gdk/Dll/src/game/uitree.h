#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "uidraw.h"

// The game's UI controls (1.26). ScreenView::setupAndRender (view, ctx) is hooked once: after each screen
// renders, the listeners get its root control (VisualTree* view +0x50 -> root UIControl +8) and its name
// ("hud_screen", "chat_screen", ...). UIControl: absolute position +0x10, flags +0x18, name std::string
// +0x20, parent-relative position +0x40, size +0x48, children vector<shared_ptr<UIControl>> +0x98,
// components vector +0xB8. Positions written there stick until the game lays the screen out again.
namespace UiTree
{
    using Listener = void (*)(uintptr_t root, const std::string& screen);
    bool Install();                 // hooks setupAndRender (once); false = signature not found
    // Called on the render thread after each screen view renders (or just before, for beforeRender).
    void Listen(Listener listener, bool beforeRender = false);

    // A game screen (pause, settings, inventory...) is open; any thread. Screens render on another thread than
    // Present, so this ends two render passes after the last one was seen.
    bool GameScreenOpen();
    bool PauseScreenOpen(); // the same for the pause screen alone
    bool ContainerOpen();   // the same when it is the inventory, a chest, a furnace...
    bool ChatOpen();        // the chat, which is no game screen here
    bool IsContainer(std::string_view screen); // by its name
    inline std::atomic<bool> pretendPaused = false; // clawz.page "pausetest:1"
    // Changes to what the game's controls draw (render thread, any screen: a filter checks itself which one is
    // rendering). Coordinates are UI units. Null members are skipped.
    struct DrawFilter
    {
        void (*image)(UiDraw::Image* pieces, size_t count); // all an image control draws
        void (*text)(float* rect, float* measure);          // drawText: x0 x1 y0 y1; font size, line padding
    };
    void AddDrawFilter(const DrawFilter& filter); // from a screen listener (the render context must be known)
    // The control whose image or text is being drawn (inside a filter), 0 = not one of a control.
    uintptr_t Drawing();
    uintptr_t Parent(uintptr_t control);

    // Stretched HUD: the game lays its HUD out for a screen of this aspect ratio and draws it over the whole picture, like
    // a stretched resolution. 0 = off. Any thread; menus and other screens stay as they are.
    void SetHudAspect(float aspect);
    float HudStretch();             // how much wider the HUD is drawn than laid out now (1 = not stretched)
    void WaitHudRestored();         // unload, after SetHudAspect(0): until the game's HUD has its own size back (300 ms at most)

    std::shared_ptr<void> HudModel(); // the HUD's ClientInstanceScreenModel; null outside a world. Any thread.
    void* RenderContext();          // MinecraftUIRenderContext of the last screen render (vt 7 drawImage), render thread
    std::string Name(uintptr_t control);
    bool Children(uintptr_t control, std::vector<uintptr_t>& out);
    uintptr_t Find(uintptr_t control, const char* name);                             // depth-first, itself included
    void FindAll(uintptr_t control, const char* name, std::vector<uintptr_t>& out); // every match
    void Collect(uintptr_t control, std::vector<uintptr_t>& out);                   // itself + descendants
    void UpdatePositions(uintptr_t control);                    // descendants' absolute positions from its own
    bool SetX(uintptr_t control, float x);                      // moves it (and its descendants) horizontally
    bool MoveAway(uintptr_t root, const char* name, bool away); // 20000 px to the right while `away`
    void LogTree(uintptr_t control, int maxDepth = 7);          // "ui:" log lines: name (position  size)
    void RequestLog(const char* screen);                        // logs that screen's tree when it next renders
}
