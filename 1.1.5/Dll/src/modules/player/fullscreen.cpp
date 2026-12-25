// Fullscreen: F11 switches between fullscreen and a normal window, like in most Windows games. 1.1.5 has no
// key for it. The switch is ApplicationView::TryEnterFullScreenMode / ExitFullScreenMode on the game's UI
// thread (CoreWindowInput::ToggleFullscreen, posted from the key handler in core/input.cpp).
#include "common.h"

namespace
{
    class Fullscreen : public Module
    {
    public:
        Fullscreen() : Module("Fullscreen", "F11 switches between fullscreen and windowed", Category::Misc) { enabled = true; }
        void OnFrame() override { State::fullscreenKey = true; }
        void OnDisable() override { State::fullscreenKey = false; }
    };
}

Module* CreateFullscreen() { return new Fullscreen(); }
