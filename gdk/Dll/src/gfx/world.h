#pragma once
#include <cstdint>
#include <vector>
#include <atomic>
#include "imgui.h"

// World-space drawing for 1.26 (Hitboxes, Waypoints, Jump Circles, China Hat, Block Overlay, ...).
//
// Geometry goes through the game's own renderer: LevelRenderer::renderLevel is hooked (camera.cpp) and,
// right after the world is drawn, each enabled module's OnWorld() runs on the render thread with the
// level's ScreenContext. Shapes are built with the game's Tessellator and drawn by
// MeshHelpers::renderMeshImmediately: lines with the LevelRendererPlayer's "selection_box" material,
// fills with "particles_blend" (blended, depth-tested), x-ray fills with "ui_fill_color" (no depth test).
// Material names hash with FNV-1 (not 1a): a wrong hash returns a fallback material that draws nothing. Vertices are relative to the LevelRendererPlayer origin (+0x660, the camera's position).
//
// 2D labels: Project() maps a world point to screen pixels with the GameRenderer's last view and
// projection matrices (MinecraftGame +0x1440 -> +0x388 / +0x408), usable from the ImGui (Present) thread.
namespace World
{
    struct Vec3
    {
        float x, y, z;
        Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
        Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
        Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    };

    void ResearchMaterials(); // clawz.page matscan: log the level renderer's materials
    void ResearchFillName(const char* name); // clawz.page fillname:<material> (empty = back to the LRP one)
    void Install(); // signatures; before the modules are created
    bool Installed();

    // camera.cpp: renderLevel returned (render thread). Runs the modules' OnWorld().
    // zoomX / zoomY: how much Zoom, FOV Changer and Aspect Ratio enlarge this frame (1 = as the game has it).
    void RenderLevel(void* levelRenderer, void* screenContext, float zoomX, float zoomY);
    // game.cpp: the client level ticked (client tick thread). Refreshes the actor list.
    void LevelTicked(void* level);

    bool Ready();       // a world frame was rendered recently
    Vec3 Origin();      // render origin (camera position) of the last world frame
    float PartialTick(); // interpolation between ticks (0..1)

    // Drawing: only inside Module::OnWorld. Colors are IM_COL32. Filled shapes are double-sided, except
    // `xray` ones (drawn over everything, no depth test): the game's material for them shows only the front,
    // so turn them toward the camera (like Break Progress' edges).
    void Line(const Vec3& a, const Vec3& b, ImU32 color);
    void BoxOutline(const Vec3& min, const Vec3& max, ImU32 color);
    void Quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, ImU32 color);
    void Quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, ImU32 ca, ImU32 cb, ImU32 cc, ImU32 cd, bool xray = false);
    void Triangle(const Vec3& a, const Vec3& b, const Vec3& c, ImU32 color);
    void Triangle(const Vec3& a, const Vec3& b, const Vec3& c, ImU32 ca, ImU32 cb, ImU32 cc, bool xray = false);
    void BoxFill(const Vec3& min, const Vec3& max, ImU32 color);

    Vec3 CameraPos(); // the local player's interpolated eye
    Vec3 ViewPos();   // where the camera is (= Origin(); differs from CameraPos in third person)
    uintptr_t Level(); // the client level of the last tick (0 = none)
    ImU32 Rainbow(float t, float alpha = 1.f, float saturation = 0.65f); // t in turns

    // The camera of the last world frame: view and projection (glm, column-major), its position and a count that goes
    // up with every world frame. false before the first one.
    bool Camera(float view[16], float proj[16], Vec3& position, unsigned& frame);
    unsigned CameraFrame(); // that number alone

    // One of the game's own particles (Off::ParticleType). Client tick thread only.
    void SpawnParticle(uintptr_t level, int type, const Vec3& at);
    bool DepthProjection(float& a, float& b); // view depth = b / (depth buffer value - a)

    // World point -> screen pixels (ImGui display). false when behind the camera.
    bool Project(const Vec3& p, ImVec2& out);
    float Distance(const Vec3& p); // from the camera

    // Actors of the client level (copied once per tick). Pointers can go stale: read through Game::Read.
    std::vector<uintptr_t> Actors();
    // Interpolated actor data (render position between the last two ticks).
    bool ActorEye(uintptr_t actor, Vec3& out);              // StateVector position (eye level)
    bool ActorBox(uintptr_t actor, Vec3& min, Vec3& max);   // AABB, moved to the interpolated position
    bool ActorRotation(uintptr_t actor, float& pitch, float& yaw);
    // Block selection (the game's outline): box of the targeted block (real shape: slabs, stairs, ...) and
    // the targeted face (0 down, 1 up, 2 north, 3 south, 4 west, 5 east; -1 unknown). False when the game
    // showed no selection in the last ~0.15 s.
    bool Selection(Vec3& min, Vec3& max, int& face);
    inline std::atomic<bool> hideVanillaSelection = false; // Block Overlay: skip the game's outline
    // Actor state from its ECS components (false / empty when unreadable).
    bool IsPlayer(uintptr_t actor);
    bool Invisible(uintptr_t actor);
    bool Sneaking(uintptr_t actor);
    bool OnGround(uintptr_t actor);
    bool ActorTickPos(uintptr_t actor, Vec3& now, Vec3& prev); // StateVector position this tick / last tick (eye level)
    int Players(uintptr_t* out, int max);                     // players among Actors() (the local one included)
    inline bool EntityPos(uintptr_t actor, Vec3& out) { return ActorEye(actor, out); } // 1.1.5 name
}
