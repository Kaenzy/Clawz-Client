// Smooth Camera: the camera turn hook (camera.cpp) hands the game an eased share of the mouse movement.
#include "common.h"
#include "camera.h"

namespace
{
    using namespace ModuleUtil;

    class SmoothCamera : public Module
    {
    public:
        SmoothCamera() : Module("Smooth Camera", "Cinematic camera: mouse movement glides smoothly", Category::Player)
        {
            settings.push_back(Setting::MakeSlider("Smoothness", 5.f, 1.f, 10.f, "%.0f"));
        }
        void OnFrame() override { State::cinematicSmoothing = State::open ? 0.f : SmoothingRate(settings[0].value); }
        void OnDisable() override { State::cinematicSmoothing = 0.f; }
    };
}

Module* CreateSmoothCamera()
{
    auto* m = new SmoothCamera();
    m->available = Camera::TurnHooked();
    return m;
}
