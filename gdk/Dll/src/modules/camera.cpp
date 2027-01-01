// Camera hooks shared by several modules (see camera.h).
#include "camera.h"
#include "common.h"
#include "sigs.h"
#include "options.h"
#include "world.h"
#include "ecs.h"

namespace
{
    using namespace ModuleUtil;

    bool s_fovHooked = false, s_turnHooked = false;
    std::atomic<DWORD> s_renderThread = 0;
    std::atomic<uintptr_t> s_lrp = 0;
    bool s_freelookHooked = false;

    // The world projection is built from two scale factors kept in the LevelRendererPlayer
    // (LevelRenderer +0x468): x +0xF58, y +0xF6C, each 1 / tan(fov / 2). Changing them after
    // renderLevel takes effect for the frame being drawn.
    using Off::kLevelRendererPlayer, Off::kFovX, Off::kFovY;

    using RenderLevelFn = void(__fastcall*)(void* levelRenderer, void* screenContext, void* a3);
    RenderLevelFn oRenderLevel;
    void __fastcall hkRenderLevel(void* levelRenderer, void* screenContext, void* a3)
    {
        s_renderThread = GetCurrentThreadId();
        oRenderLevel(levelRenderer, screenContext, a3);
        uintptr_t lrp = 0;
        float sx = 0.f, sy = 0.f;
        if (!Game::Read(reinterpret_cast<uintptr_t>(levelRenderer) + kLevelRendererPlayer, lrp) || !lrp || !Game::Read(lrp + kFovX, sx) ||
            !Game::Read(lrp + kFovY, sy) || sy <= 0.f || sx <= 0.f)
            return World::RenderLevel(levelRenderer, screenContext, 1.f, 1.f);
        s_lrp = lrp;
        float m[16] = {};
        for (int i = 0; i < 16; i++) Game::Read(lrp + kFovX + i * 4, m[i]);
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            Log("camera: projection %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f", m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
        }
        const float fov = 2.f * std::atan(1.f / sy) * 180.f / kPi;
        float want = fov;
        if (Camera::fovChanger) want = Camera::fovChanger->FilterFov(want);
        if (Camera::zoom) want = Camera::zoom->FilterFov(want);
        want = std::clamp(want, 1.f, 175.f);
        State::cameraFov = want;
        // x scale = y scale / aspect: Aspect Ratio stretches the world by projecting for another aspect.
        const float aspect = sy / sx, wantAspect = Camera::aspect ? Camera::aspect->FilterAspect(aspect) : aspect;
        const bool change = std::fabs(want - fov) >= 0.001f || std::fabs(wantAspect - aspect) >= 1e-5f;
        const float k = change ? std::tan(fov * 0.5f * kPi / 180.f) / std::tan(want * 0.5f * kPi / 180.f) : 1.f;
        // The game's own copy of the projection keeps the old view: labels need to know what is really shown.
        World::RenderLevel(levelRenderer, screenContext, change ? k * aspect / wantAspect : 1.f, k);
        if (!change) return;
        Game::Write(lrp + kFovX, sy * k / wantAspect);
        Game::Write(lrp + kFovY, sy * k);
    }

    // LocalPlayer::applyTurnDelta(player, const Vec2& delta): the mouse turn (degrees) for this frame.
    // Zoom scales it down; smoothing collects it as "pending" and hands the game an eased share per
    // call, so nothing is lost: when smoothing stops, the remainder is delivered quickly.
    using TurnFn = void(__fastcall*)(void* player, const float* delta);
    TurnFn oTurn;
    float s_pendingX = 0.f, s_pendingY = 0.f;
    LARGE_INTEGER s_lastTurn = {}, s_debugTurn = {};
    std::atomic<float> s_turnPitch = 0.f, s_turnYaw = 0.f, s_debugTurnSpeed = 90.f; // Camera::DebugTurn, added to the next turn
    std::atomic<bool> s_looking = false; // Freelook was active in the last camera update
    std::atomic<int> s_returning = 0;    // camera updates left in which the view is put back after Freelook

    void __fastcall hkTurn(void* player, const float* delta)
    {
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        const float dt = s_lastTurn.QuadPart ? std::clamp(float(now.QuadPart - s_lastTurn.QuadPart) / freq.QuadPart, 0.f, 0.1f) : 0.f;
        s_lastTurn = now;

        const float scale = State::mouseScale;
        float d[2] = {delta[0] * scale + s_turnPitch.exchange(0.f), delta[1] * scale + s_turnYaw.exchange(0.f)};
        if (s_debugTurn.QuadPart > now.QuadPart) d[1] += s_debugTurnSpeed * dt; // clawz.page turntest: a steady turn to test effects in motion
        float rate = std::max(State::zoomSmoothing.load(), State::cinematicSmoothing.load());
        const bool pending = std::fabs(s_pendingX) + std::fabs(s_pendingY) > 0.01f;
        if (rate <= 0.f && pending) rate = 30.f; // smoothing just ended: let the remainder flow out fast
        if (rate > 0.f)
        {
            s_pendingX += d[0];
            s_pendingY += d[1];
            const float share = 1.f - std::exp(-rate * dt);
            d[0] = s_pendingX * share;
            d[1] = s_pendingY * share;
            s_pendingX -= d[0];
            s_pendingY -= d[1];
        }
        else if (s_pendingX != 0.f || s_pendingY != 0.f)
        {
            d[0] += s_pendingX; // tiny leftover: deliver it directly
            d[1] += s_pendingY;
            s_pendingX = s_pendingY = 0.f;
        }
        if (State::freelook || s_looking || s_returning > 0)
        {
            const Game::RotationHold hold(reinterpret_cast<uintptr_t>(player)); // the camera turns, the head doesn't
            oTurn(player, d);
        }
        else
            oTurn(player, d);
    }

    // Freelook. Every frame a camera system turns the player to where the active camera looks:
    // _updatePlayer(CameraComponent*, UpdatePlayerFromCameraComponent*, Actor*). While Freelook is held that call
    // is left out, and the turn itself (hkTurn) runs with the player's rotation held, because it moves the head
    // directly. So mouse look moves only the camera. On release the camera is pointed back along the player's
    // view with the game's own function for it (Sigs::CameraSetDirection, which the game uses when a camera
    // becomes active). It sets the angles the camera keeps itself (CameraDirectLookComponent in first person,
    // CameraOrbitComponent in third), so the view returns exactly, in every perspective. It needs the camera's
    // entity: found by its component in the cameras' registry, which the system's tick has at +0x10.
    struct EntityContext
    {
        uint8_t* registry; // EntityRegistry, its entt registry at +0x30
        const entt::basic_registry<EntityId>* entt;
        EntityId entity;
    };
    using CameraTickFn = void(__fastcall*)(void* self);
    using UpdatePlayerFn = void(__fastcall*)(void* camera, void* lookMode, void* actor);
    using SetDirectionFn = void(__fastcall*)(EntityContext* camera, void* component, void* lookMode, const float* direction);
    CameraTickFn oCameraTick;
    UpdatePlayerFn oUpdatePlayer;
    SetDirectionFn s_setDirection;
    uintptr_t s_cameraSystem = 0; // during the tick only
    void* s_returnCamera = nullptr;

    void __fastcall hkCameraTick(void* self)
    {
        s_cameraSystem = reinterpret_cast<uintptr_t>(self);
        oCameraTick(self);
        s_cameraSystem = 0;
    }

    // Points `camera` where the actor looks. False when its entity isn't found.
    bool LookWithActor(void* camera, void* lookMode, uintptr_t actor)
    {
        float yaw = 0.f, pitch = 0.f;
        EntityContext ctx{};
        if (!s_cameraSystem || !Game::Read(s_cameraSystem + 0x10, ctx.registry) || !ctx.registry || actor != Game::LocalPlayer() ||
            !Game::PlayerRotation(yaw, pitch))
            return false;
        ctx.entt = reinterpret_cast<const entt::basic_registry<EntityId>*>(ctx.registry + 0x30);
        const auto* cameras = ctx.entt->storage<Game::CameraComponent>();
        if (!cameras) return false;
        for (auto [entity, component] : cameras->each())
            if (&component == camera)
            {
                const float y = yaw * kPi / 180.f, p = pitch * kPi / 180.f;
                const float direction[3] = {-std::sin(y) * std::cos(p), -std::sin(p), std::cos(y) * std::cos(p)};
                ctx.entity = entity;
                s_setDirection(&ctx, camera, lookMode, direction);
                return true;
            }
        return false;
    }

    void __fastcall hkUpdatePlayer(void* camera, void* lookMode, void* actor)
    {
        if (State::freelook)
        {
            s_looking = true;
            return;
        }
        if (s_looking) s_looking = false, s_returning = 12, s_returnCamera = nullptr;
        if (s_returning > 0)
        {
            // Leaving third person switches to another camera a frame or two later: done once the same camera
            // was put back three times in a row (the player isn't turned meanwhile).
            static int same = 0;
            same = camera == s_returnCamera ? same + 1 : 1;
            s_returnCamera = camera;
            --s_returning;
            const bool ok = LookWithActor(camera, lookMode, reinterpret_cast<uintptr_t>(actor));
            if (!ok) Log("freelook: camera entity not found, the view stays where it is");
            if (!ok || same >= 3) s_returning = 0;
            if (ok) return;
        }
        oUpdatePlayer(camera, lookMode, actor);
    }

    // Options::getPerspective(options): read every frame, so it also hands the Options object to
    // GameOptions. Camera::forcePerspective >= 0 and lookBehind override the result (Freelook, Snaplook).
    using GetPerspectiveFn = int(__fastcall*)(void* options);
    GetPerspectiveFn oGetPerspective;
    bool s_perspectiveHooked = false;
    int Shown(int real)
    {
        const int forced = Camera::forcePerspective, view = forced >= 0 ? forced : real;
        return !Camera::lookBehind ? view : view == 2 ? 1 : 2;
    }
    int __fastcall hkGetPerspective(void* options)
    {
        GameOptions::Capture(options);
        return Shown(oGetPerspective(options));
    }
}

namespace Camera
{
    void Install()
    {
        s_setDirection = reinterpret_cast<SetDirectionFn>(Sigs::Resolve(Sigs::CameraSetDirection));
        s_freelookHooked = s_setDirection &&
                           Hook(Sigs::Resolve(Sigs::UpdatePlayerFromCameraTick), &hkCameraTick, reinterpret_cast<void**>(&oCameraTick), "camera system tick") &&
                           Hook(Sigs::Resolve(Sigs::UpdatePlayerFromCamera), &hkUpdatePlayer, reinterpret_cast<void**>(&oUpdatePlayer), "_updatePlayer");
        s_perspectiveHooked = Hook(Sigs::Resolve(Sigs::OptionsGetPerspective), &hkGetPerspective, reinterpret_cast<void**>(&oGetPerspective), "Options::getPerspective");
        s_fovHooked = Hook(Sigs::Resolve(Sigs::LevelRendererRenderLevel), &hkRenderLevel, reinterpret_cast<void**>(&oRenderLevel), "LevelRenderer::renderLevel");
        s_turnHooked = Hook(Sigs::Resolve(Sigs::LocalPlayerApplyTurnDelta), &hkTurn, reinterpret_cast<void**>(&oTurn), "LocalPlayer::applyTurnDelta");
    }
    void DebugTurnFor(double seconds, float speed)
    {
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        s_debugTurnSpeed = speed;
        s_debugTurn.QuadPart = now.QuadPart + static_cast<LONGLONG>(seconds * freq.QuadPart);
    }
    bool FovHooked() { return s_fovHooked; }
    bool TurnHooked() { return s_turnHooked; }
    DWORD RenderThread() { return s_renderThread; }
    uintptr_t LevelRendererPlayer() { return s_lrp; }
    bool FreelookHooked() { return s_freelookHooked; }
    void DebugTurn(float pitch, float yaw) // clawz.page turn
    {
        s_turnPitch = s_turnPitch + pitch;
        s_turnYaw = s_turnYaw + yaw;
    }
    int Perspective()
    {
        const int* p = GameOptions::As<int>(GameOptions::kPerspective);
        return p ? *p : 0;
    }
    int View() { return Shown(Perspective()); }
    bool ThirdPerson() { return View() != 0; }
    bool PerspectiveHooked() { return s_perspectiveHooked; }
}
