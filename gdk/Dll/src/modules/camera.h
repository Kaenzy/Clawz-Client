#pragma once
#include <windows.h>
#include <atomic>

// Camera hooks shared by several modules (camera.cpp):
//   LevelRenderer::renderLevel          -> the world projection's FOV scale (LevelRendererPlayer +0xF58 / +0xF6C):
//                                          FOV Changer, Zoom; State::cameraFov (motion blur)
//   LocalPlayer::applyTurnDelta         -> slower turning while zoomed (State::mouseScale), Smooth Camera /
//                                          zoom smoothing
namespace Camera
{
    void Install(); // before the modules are created
    void DebugTurnFor(double seconds, float speed); // clawz.page turntest
    bool FovHooked();
    bool TurnHooked();
    DWORD RenderThread(); // thread that renders the world (renderLevel)
    uintptr_t LevelRendererPlayer(); // last one seen by renderLevel (0 before)
    bool FreelookHooked(); // _updatePlayer (State::freelook: the camera turns, the player doesn't)
    void DebugTurn(float pitch, float yaw); // clawz.page "turn:p,y": a mouse turn in degrees
    int Perspective();     // the perspective option (0 first person, 1 third person back, 2 front)

    int View();            // the one on screen: Freelook's and Snaplook's included
    bool ThirdPerson();    // the own player model is visible (forced perspective included)

    // FOV filters (degrees, vertical), applied in this order to the world camera's FOV.
    struct FovFilter
    {
        virtual float FilterFov(float fov) const = 0;
    };
    inline const FovFilter* fovChanger = nullptr;
    inline const FovFilter* zoom = nullptr;
    // World aspect ratio filter (Aspect Ratio): window aspect in, wanted projection aspect out (render thread).
    struct AspectFilter
    {
        virtual float FilterAspect(float aspect) = 0;
    };
    inline AspectFilter* aspect = nullptr;
    // x scale for the first-person hand, which has its own projection (Aspect Ratio "Stretch hand").
    inline std::atomic<float> handStretch = 1.f;
    // >= 0: Options::getPerspective returns this (0 first person, 1 third person back, 2 front).
    inline std::atomic<int> forcePerspective = -1;
    // Snaplook, on top of that: the view from the front, or from the back for somebody who plays in the front view.
    inline std::atomic<bool> lookBehind = false;
    bool PerspectiveHooked();
}
