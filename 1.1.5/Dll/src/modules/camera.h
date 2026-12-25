#pragma once
#include <windows.h>

// Camera hooks shared by several modules (camera.cpp):
//   GameRenderer::getFov @0x1405B6830        -> FOV Changer, Zoom, Static FOV; also the game renderer (local player),
//                                               the render thread and State::cameraFov (motion blur)
//   Options::getSensitivity @0x140487400     -> slower turning while zoomed (State::mouseScale)
//   camera turn @0x140351C30                 -> Smooth Camera / zoom smoothing, Freelook's rotation offset
namespace Camera
{
    void Install(); // before the modules are created: getFov also locates the options map
    bool FovHooked();
    bool TurnHooked();
    bool ThirdPerson(); // the own player model is visible
    DWORD RenderThread(); // thread that last asked for the world FOV (= the render thread)

    // FOV filters, applied in this order to the world camera's FOV (the held item keeps its own).
    struct FovFilter
    {
        virtual float FilterFov(float fov) const = 0;
    };
    inline const FovFilter* fovChanger = nullptr;
    inline const FovFilter* zoom = nullptr;
    inline const bool* staticFov = nullptr; // Static FOV module's enabled flag: no sprint / speed FOV change

    inline float benchFrame = 0.f; // dev: State::benchYawRate turns as if every frame took this many seconds (0 = real time)
}
