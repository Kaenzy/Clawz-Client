#pragma once
#include <d3d11.h>
#include <cstdint>
#include "imgui.h"

// World-space drawing for render modules (China Hat, Jump Circles, Waypoints, ...).
//
// Camera: the game multiplies WORLDVIEWPROJ = P * V * W from three matrix stacks (projection
// 0x14192AEF0, view 0x14192AEB0, world 0x14192AED0) right before each draw; the hook on that upload
// keeps the last world P and V. Geometry is queued by modules' OnWorld() and drawn right before the
// game clears depth for the first-person hand (world finished, its depth still bound), so shapes are
// hidden behind blocks and the hand stays in front. Project() maps the same camera to screen pixels
// for ImGui labels.
namespace World
{
    struct Vec3
    {
        float x, y, z;
        Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
        Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
        Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    };

    void Install(); // hooks; after MH_Initialize

    // dllmain: right before the hand's depth clear (or, without one, at the start of the UI stage).
    // Draws into `target` (the back buffer), depth-tested against `depth` when it matches.
    void Render(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, ID3D11DepthStencilView* depth);
    bool DepthMatches(ID3D11RenderTargetView* target, ID3D11DepthStencilView* depth); // same size + samples
    void NewFrame(); // Present: next frame may render again
    // Shader pack running: shapes go into their own transparent target (SetDeferred before Render) and are put over
    // the pack's final image with CompositeOverlay (handDepth = depth buffer holding the first-person hand alone, or null).
    void SetDeferred(bool on);
    void CompositeOverlay(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* back, ID3D11ShaderResourceView* handDepth, bool handMs);
    void CameraSetup(const void* stack); // game camera setup returned: its view/projection stack tops = the world camera
    void Release();  // unload
    // Current tops of the game's view / projection matrix stacks (what the next draw uses).
    bool StackCamera(float* view, float* proj);
    // Projection of this frame's world camera (camera setup); false before it ran.
    bool WorldProjection(float* proj);
    // View + projection of this frame's world camera (camera setup); false before it ran.
    bool WorldCamera(float* view, float* proj);

    // Camera of the last rendered world frame. Positions are absolute world coordinates.
    bool Ready();
    Vec3 CameraPos(); // the local player's eye (the origin the game renders around)
    Vec3 ViewPos();   // where the camera actually is (differs in third person)
    float PartialTick(); // render interpolation between ticks (0..1)
    void SetPartialTick(float a);
    // World point -> screen pixels (ImGui display). false when behind the camera.
    bool Project(const Vec3& p, ImVec2& out);
    float Distance(const Vec3& p);

    // Geometry for this frame (call from Module::OnWorld). `xray` = drawn over everything.
    void Triangle(const Vec3& a, const Vec3& b, const Vec3& c, ImU32 ca, ImU32 cb, ImU32 cc, bool xray = false);
    void Quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, ImU32 ca, ImU32 cb, ImU32 cc, ImU32 cd, bool xray = false);

    // Interpolated entity positions (eye level, like Entity +0x88).
    bool EntityPos(uintptr_t entity, Vec3& out);
    // Same names as in the 1.26.51 client, for the shared modules.
    inline bool Installed() { return true; }
    int Players(uintptr_t* out, int max);
    bool Sneaking(uintptr_t entity);
    bool OnGround(uintptr_t entity);
    bool ActorTickPos(uintptr_t entity, Vec3& now, Vec3& prev); // position this tick / last tick (eye level)
    bool ActorRotation(uintptr_t entity, float& pitch, float& yaw);

    ImU32 Rainbow(float t, float alpha = 1.f, float saturation = 0.65f); // t in turns
}
