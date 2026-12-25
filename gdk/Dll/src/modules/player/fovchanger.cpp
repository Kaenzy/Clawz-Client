// FOV Changer: scales the world FOV (renderLevel hook in camera.cpp) by setting / the game's FOV setting,
// so sprint / underwater effects still apply on top of the custom value.
#include "common.h"
#include "camera.h"
#include "options.h"

namespace
{
    using namespace ModuleUtil;

    class FovChanger : public Module, public Camera::FovFilter
    {
    public:
        FovChanger() : Module("FOV Changer", "Set any field of view, beyond the in-game slider", Category::Player)
        {
            settings.push_back(Setting::MakeSlider("Field of view", 100.f, 30.f, 150.f, "%.0f°"));
        }
        float FilterFov(float fov) const override
        {
            if (!enabled) return fov;
            const float* setting = GameOptions::As<float>(GameOptions::kFov);
            const float base = setting && *setting >= 10.f && *setting <= 180.f ? *setting : 70.f;
            return fov * (settings[0].value / base);
        }
    };
}

Module* CreateFovChanger()
{
    auto* m = new FovChanger();
    m->available = Camera::FovHooked();
    Camera::fovChanger = m;
    return m;
}
