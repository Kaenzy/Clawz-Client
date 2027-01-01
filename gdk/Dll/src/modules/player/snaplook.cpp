// Snaplook: while the key is held the camera looks at the player from the front (the game's own third view), so you see
// what is behind you. Neither the player nor the mouse turns, and the game's own view setting stays as it is.
#include "common.h"
#include "camera.h"

namespace
{
    using namespace ModuleUtil;

    class Snaplook : public Module
    {
    public:
        Snaplook() : Module("Snaplook", "Hold the key to quickly look behind you", Category::Player)
        {
            key = 'X';
            holdKey = true;
            keyHint = "Hold this key to look behind you";
        }
        void OnFrame() override { Camera::lookBehind = key && State::keyDown[key] && InWorldInput(); }
        void OnDisable() override { Camera::lookBehind = false; }
    };
}

Module* CreateSnaplook()
{
    auto* m = new Snaplook();
    m->available = Camera::PerspectiveHooked();
    return m;
}
