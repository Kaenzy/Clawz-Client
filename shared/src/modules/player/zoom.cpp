// Zoom: divides the world FOV (getFov hook in camera.cpp); slower + optionally smoothed turning while zoomed.
#include "common.h"
#include "camera.h"
#include "version.h"

namespace
{
    using namespace ModuleUtil;

    // The module keybind is the zoom key (held). While zooming, camera turning is scaled down
    // (State::mouseScale, applied in the Options::getSensitivity hook below).
    class Zoom : public Module, public Camera::FovFilter
    {
    public:
        Zoom() : Module("Zoom", "Hold the keybind to zoom in smoothly", Category::Player)
        {
            key = 'C';
            holdKey = true;
            keyHint = "Hold this key to zoom";
            settings.push_back(Setting::MakeSlider("Zoom level", 4.f, 2.f, 10.f, "%.0fx"));
            settings.push_back(Setting::MakeToggle("Smooth animation", true));
            settings.push_back(Setting::MakeSlider("Animation speed", kZoomSpeed, 1.f, 10.f, "%.0f").Under(kSmooth));
            settings.push_back(Setting::MakeSlider("Sensitivity while zoomed", 40.f, 5.f, 100.f, "%.0f%%"));
            settings.push_back(Setting::MakeToggle("Smooth camera", true));
            settings.push_back(Setting::MakeSlider("Camera smoothness", 5.f, 1.f, 10.f, "%.0f").Under(kSmoothCamera));
            settings.push_back(Setting::MakeToggle("Scroll to zoom", true));
        }
        enum { kLevel, kSmooth, kSpeed, kSensitivity, kSmoothCamera, kSmoothness, kScroll };

        void OnFrame() override
        {
            // Only in-world: holding the key while typing in chat or in a menu must not zoom.
            const bool held = key && State::keyDown[key] && !State::open && !State::gameCursorVisible;
            // Speed 1..10: the zoom takes about 0.45 s .. 0.08 s.
            const float speed = 1.f + 1.2f * S(kSpeed).value;
            t = S(kSmooth).on ? Approach(t, held ? 1.f : 0.f, speed) : (held ? 1.f : 0.f);

            // Scroll while zooming: up = closer, each notch x1.25, eased; back to the setting on release.
            State::zoomScroll = held && S(kScroll).on;
            const int wheel = State::zoomWheel.exchange(0);
            if (!held) level = S(kLevel).value;
            else if (wheel) level = std::clamp(level * std::pow(1.25f, wheel / static_cast<float>(WHEEL_DELTA)), 1.5f, 60.f);
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            shown = S(kSmooth).on ? shown + (level - shown) * (1.f - std::exp(-dt * speed * 2.f)) : level;
            if (t <= 0.f) shown = level;

            // Blend from normal to the zoomed sensitivity together with the zoom animation; deeper
            // scroll zoom turns slower still, so aiming stays steady.
            const float zoomed = S(kSensitivity).value / 100.f * std::min(1.f, S(kLevel).value / shown);
            State::mouseScale = 1.f + (zoomed - 1.f) * EaseOutCubic(t);
            State::zoomSmoothing = S(kSmoothCamera).on && held ? SmoothingRate(S(kSmoothness).value) : 0.f;
        }
        void OnDisable() override
        {
            t = 0.f;
            State::zoomScroll = false;
            State::mouseScale = 1.f;
            State::zoomSmoothing = 0.f;
        }
        float Apply(float fov) const
        {
            if (!enabled || t <= 0.f) return fov;
            return fov / (1.f + (shown - 1.f) * EaseOutCubic(t));
        }
        float FilterFov(float fov) const override { return Apply(fov); }

    private:
        float t = 0.f;
        float level = 4.f, shown = 4.f; // scroll zoom target / animated value
    };
}

Module* CreateZoom()
{
    auto* m = new Zoom();
    m->available = Camera::FovHooked();
    Camera::zoom = m;
    return m;
}
