// Motion Blur: computes the camera motion for blur.cpp (drawn from dllmain's Present hook).
#include "common.h"
#include "blur.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Motion Blur (drawn in blur.cpp)
    // Styles:
    //   Camera (clean)      directional blur from the camera's rotation
    //   Hybrid (buttery)    camera blur + a light frame blend that softens frame-to-frame steps
    //   Cinematic           per-pixel reprojection with depth: turning and moving (near streaks more)
    //   Classic (trails)    frame accumulation
    // Camera motion = change of yaw/pitch/position since the last frame, normalised to 60 FPS,
    // scaled by Amount (shutter) and eased so the blur swells and fades instead of flickering.
    MotionBlur::CameraParams s_blurParams;

    class MotionBlurModule : public Module
    {
    public:
        MotionBlurModule() : Module("Motion Blur", "Smooth camera motion blur", Category::Render)
        {
            settings.push_back(Setting::MakeChoice("Style", 0, {"Camera (clean)", "Hybrid (buttery)", "Cinematic (turn + move)", "Classic (trails)"}));
            settings.push_back(Setting::MakeSlider("Amount", 50.f, 1.f, 100.f, "%.0f%%"));
            settings.push_back(Setting::MakeToggle("Only in-world", true));
            settings.push_back(Setting::MakeToggle("Keep HUD sharp", true));
            settings.push_back(Setting::MakeToggle("Smooth sampling (dither)", true));
            settings.push_back(Setting::MakeToggle("Accurate perspective", true));
        }
        void OnFrame() override
        {
            const int style = settings[0].choice;
            const bool active = !(settings[2].on && State::gameCursorVisible) && !State::open; // menus stay sharp
            const float amount = settings[1].value / 100.f;
            State::motionBlurStyle = style;
            State::blurKeepHudSharp = settings[3].on;
            State::blurNeedsDepth = active && style == 2;
            if (!active)
            {
                Stop();
                return;
            }
            if (style == 3) // classic: keep 0.24..0.93 of the previous image per 1/60 s
            {
                State::motionBlur = 0.23f + amount * 0.70f;
                s_blurParams.moving = false;
                return;
            }
            // Camera styles; hybrid also blends 0.10..0.40 of the previous image.
            State::motionBlur = style == 1 ? 0.10f + amount * 0.30f : 1.f;

            const float dt = ImGui::GetIO().DeltaTime;
            float yaw = 0.f, pitch = 0.f;
            Game::Vec3 pos{};
            float tYaw = 0.f, tPitch = 0.f, tPos[3] = {};
            if (Game::PlayerRotation(yaw, pitch) && Game::PlayerPosition(pos, yaw) && dt > 0.f)
            {
                if (hasLast)
                {
                    const float k = (1.f / 60.f) / dt * amount * 1.5f; // per 1/60 s, times the shutter
                    tYaw = std::clamp(std::remainder(yaw - lastYaw, 360.f) * k, -60.f, 60.f);
                    tPitch = std::clamp((pitch - lastPitch) * k, -60.f, 60.f);
                    const float d[3] = {pos.x - lastPos.x, pos.y - lastPos.y, pos.z - lastPos.z};
                    if (std::fabs(d[0]) + std::fabs(d[1]) + std::fabs(d[2]) < 8.f) // ignore teleports/respawns
                        for (int i = 0; i < 3; ++i) tPos[i] = d[i] * k;
                }
                lastYaw = yaw;
                lastPitch = pitch;
                lastPos = pos;
                hasLast = true;
            }
            else hasLast = false;

            const float e = 1.f - std::exp(-dt * 22.f);
            sYaw += (tYaw - sYaw) * e;
            sPitch += (tPitch - sPitch) * e;
            for (int i = 0; i < 3; ++i) sPos[i] += (tPos[i] - sPos[i]) * e;

            constexpr float kDeg = 3.14159265f / 180.f;
            const ImVec2 disp = ImGui::GetIO().DisplaySize;
            const float fov = std::clamp(State::cameraFov.load(), 5.f, 170.f) * kDeg;
            MotionBlur::CameraParams& p = s_blurParams;
            p.yScale = 1.f / std::tan(fov * 0.5f);
            p.xScale = p.yScale * disp.y / std::max(disp.x, 1.f);
            p.dither = settings[4].on;
            p.useDepth = style == 2;
            p.perPixel = settings[5].on || style == 2;
            const float rot = std::fabs(sYaw) + std::fabs(sPitch);
            const float move = std::fabs(sPos[0]) + std::fabs(sPos[1]) + std::fabs(sPos[2]);
            p.moving = rot > 1e-3f || (p.useDepth && move > 1e-4f);
            if (p.perPixel)
            {
                // View basis (view -> world columns: right, up, forward) in Minecraft's axes:
                // yaw 0 = +Z (south), yaw grows turning right, pitch > 0 looks down.
                float r[9], rp[9];
                Basis(yaw * kDeg, pitch * kDeg, r);
                Basis((yaw - sYaw) * kDeg, (pitch - sPitch) * kDeg, rp);
                // current view -> previous view: M = Rp^T * R, t = Rp^T * (C - Cprev)
                for (int i = 0; i < 3; ++i)
                {
                    for (int j = 0; j < 3; ++j)
                        p.m[i * 3 + j] = rp[0 * 3 + i] * r[0 * 3 + j] + rp[1 * 3 + i] * r[1 * 3 + j] + rp[2 * 3 + i] * r[2 * 3 + j];
                    p.t[i] = rp[0 * 3 + i] * sPos[0] + rp[1 * 3 + i] * sPos[1] + rp[2 * 3 + i] * sPos[2];
                }
            }
            else
            {
                p.velX = std::tan(std::clamp(sYaw * kDeg, -1.2f, 1.2f)) * p.xScale * 0.5f;
                p.velY = std::tan(std::clamp(sPitch * kDeg, -1.2f, 1.2f)) * p.yScale * 0.5f;
                const float len = std::sqrt(p.velX * p.velX + p.velY * p.velY);
                if (len > 0.12f) { p.velX *= 0.12f / len; p.velY *= 0.12f / len; } // fast flicks: cap the smear
            }
        }
        void OnDisable() override { Stop(); }

    private:
        // Row-major 3x3 whose columns are right, up, forward (world space).
        static void Basis(float yaw, float pitch, float out[9])
        {
            const float f[3] = {-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
            const float r[3] = {-std::cos(yaw), 0.f, -std::sin(yaw)};
            const float u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]}; // r x f
            for (int i = 0; i < 3; ++i)
            {
                out[i * 3 + 0] = r[i];
                out[i * 3 + 1] = u[i];
                out[i * 3 + 2] = f[i];
            }
        }
        void Stop()
        {
            State::motionBlur = 0.f;
            State::blurNeedsDepth = false;
            s_blurParams.moving = false;
            sYaw = sPitch = 0.f;
            sPos[0] = sPos[1] = sPos[2] = 0.f;
            hasLast = false;
        }
        float lastYaw = 0.f, lastPitch = 0.f, sYaw = 0.f, sPitch = 0.f, sPos[3] = {};
        Game::Vec3 lastPos{};
        bool hasLast = false;
    };
}

const MotionBlur::CameraParams& CurrentBlurParams() { return s_blurParams; }

Module* CreateMotionBlur() { return new MotionBlurModule(); }
