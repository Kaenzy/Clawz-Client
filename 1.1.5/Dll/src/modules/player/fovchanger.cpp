// FOV Changer: scales the world FOV (getFov hook in camera.cpp) so sprint/underwater effects still apply.
#include "common.h"
#include "camera.h"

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
        // Scale the game's result so sprint/underwater effects still apply on top of the custom value.
        float Apply(float fov) const
        {
            if (!enabled) return fov;
            float base = 0.f;
            uint8_t* opt = Game::FindOption(Game::kOptionFov);
            if (!opt || !Game::Read(reinterpret_cast<uintptr_t>(opt) + 0x98, base) || base < 10.f || base > 180.f) base = 70.f;
            return fov * (settings[0].value / base);
        }
        float FilterFov(float fov) const override { return Apply(fov); }
    };
}

Module* CreateFovChanger()
{
    auto* m = new FovChanger();
    m->available = Camera::FovHooked();
    Camera::fovChanger = m;
    return m;
}
