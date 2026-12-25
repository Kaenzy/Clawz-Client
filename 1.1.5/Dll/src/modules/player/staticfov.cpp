// Static FOV: the field of view stays the same while sprinting (or with speed / slowness, or pulling a
// bow); the getFov hook in camera.cpp pins the game's FOV modifier while this is enabled.
#include "common.h"
#include "camera.h"

namespace
{
    class StaticFov : public Module
    {
    public:
        StaticFov() : Module("Static FOV", "Keep the same field of view while sprinting", Category::Player) {}
    };
}

Module* CreateStaticFov()
{
    auto* m = new StaticFov();
    m->available = Camera::FovHooked();
    Camera::staticFov = &m->enabled;
    return m;
}
