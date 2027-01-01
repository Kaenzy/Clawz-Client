// Center Mouse: when you open the inventory or another screen, the mouse starts in the middle of the window.
// While you play, the game holds the hidden mouse on the spot where it was when the last screen closed
// (AppPlatform_GameCorePC::hideMousePointer), so the next screen begins there. See platform.cpp.
#include "common.h"
#include "platform.h"

namespace
{
    class CenterMouse : public Module
    {
    public:
        CenterMouse() : Module("Center Mouse", "Your mouse starts in the middle when you open your inventory or a menu", Category::Player) {}
        void OnEnable() override { Platform::SetCenterMouse(true); }
        void OnDisable() override { Platform::SetCenterMouse(false); }
    };
}

Module* CreateCenterMouse() { return new CenterMouse(); }
