// Motion Blur: computes the camera motion for blur.cpp (drawn in the world pass, dllmain.cpp).
#include "common.h"
#include "blur.h"
#include "camera.h"
#include "world.h"
#include "nametags.h"
#include "platform.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Motion Blur (drawn in blur.cpp)
    // Styles:
    //   Camera (clean)      directional blur from the camera's rotation
    //   Hybrid (buttery)    camera blur + a light frame blend that softens frame-to-frame steps
    //   Cinematic           per-pixel reprojection with depth: turning and moving (near streaks more)
    //   Trails              frame accumulation
    //   Natural             every pixel along its way during one refresh of the monitor (blur.h), not eased
    // Camera motion = how the world camera itself turned and moved since the last world frame (its view matrix, so
    // Freelook, third person and Smooth Camera count too), normalised to 60 FPS, scaled by Amount (shutter) and eased
    // so the blur swells and fades instead of flickering.
    MotionBlur::CameraParams s_blurParams;

    class MotionBlurModule : public Module
    {
    public:
        MotionBlurModule() : Module("Motion Blur", "Smooth camera motion blur", Category::Render)
        {
            settings.push_back(Setting::MakeChoice("Style", 0, {"Camera", "Hybrid", "Cinematic", "Trails", "Natural"})
                                   .Descs({"Blurs when you turn", "Blurs when you turn, a bit softer", "Blurs when you turn and when you move",
                                           "The last frames stay visible for a moment", "Like your eyes see it: turning and moving. In F5 players and mobs stay sharp"}));
            settings.push_back(Setting::MakeSlider("Amount", 50.f, 1.f, 100.f, "%.0f%%"));
            settings.push_back(Setting::MakeToggle("Keep HUD sharp", true).Descs({"The hotbar, chat and crosshair blur too", "Never blurs the hotbar, chat or crosshair"}));
        }
        void OnFrame() override
        {
            const int style = settings[0].choice;
#ifdef CLAWZ_HOST
            const bool active = !State::open;
#else
            const bool active = !State::gameCursorVisible && !State::open; // menus and screens stay sharp
#endif
            const float amount = settings[1].value / 100.f;
            State::motionBlurStyle = style;
            State::blurKeepHudSharp = settings[2].on;
            State::blurNeedsDepth = active && style != 3; // also to know the hand
            NameTags::Want(active && style != 3 && ThirdPerson());
            if (!active) return Stop();
            // Classic keeps 0.24..0.93 of the previous image per 1/60 s, Hybrid blends 0.10..0.40 of it.
            State::motionBlur = style == 3 ? 0.23f + amount * 0.70f : style == 1 ? 0.10f + amount * 0.30f : 1.f;
        }

        // Right before the blur is drawn, with this frame's camera.
        bool Prepare()
        {
            const int style = State::motionBlurStyle;
            MotionBlur::CameraParams& p = s_blurParams;
            if (style == 3 && State::blurKeepHudSharp)
            {
                p.moving = hasLast = false;
                return true;
            }
            const double now = Seconds();
            const float dt = static_cast<float>(std::clamp(now - lastTime, 1e-4, 0.1));
            float view[16], proj[16];
            World::Vec3 pos{};
            unsigned frame = 0;
            if (!World::Camera(view, proj, pos, frame)) return Still() || style == 3;
            if (hasLast && frame == lastFrame) return p.moving || style == 1 || style == 3; // the world was not drawn again
            if (style == 4) return Natural(view, proj, pos, frame, now, dt);
            float target[6] = {};
            if (hasLast)
            {
                const float k = (1.f / 60.f) / dt * settings[1].value / 100.f * 1.5f;
                // Current view -> previous view (right, up, forward): M = Vprev * Vcur^T, as an axis times an angle.
                float m[9];
                static const float sign[3] = {1.f, 1.f, -1.f};
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j)
                        m[i * 3 + j] = sign[i] * sign[j] * (lastView[i] * view[j] + lastView[4 + i] * view[4 + j] + lastView[8 + i] * view[8 + j]);
                const float angle = std::acos(std::clamp((m[0] + m[4] + m[8] - 1.f) * 0.5f, -1.f, 1.f));
                const float d[3] = {pos.x - lastPos.x, pos.y - lastPos.y, pos.z - lastPos.z};
                if (angle < 1.2f && std::fabs(d[0]) + std::fabs(d[1]) + std::fabs(d[2]) < 8.f) // else a teleport, respawn or perspective switch
                {
                    const float f = (angle > 1e-4f ? angle / (2.f * std::sin(angle)) : 0.5f) * k;
                    const float w[3] = {(m[7] - m[5]) * f, (m[2] - m[6]) * f, (m[3] - m[1]) * f};
                    const float len = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]), cap = len > 1.f ? 1.f / len : 1.f;
                    for (int i = 0; i < 3; ++i)
                    {
                        target[i] = w[i] * cap;
                        target[3 + i] = sign[i] * (lastView[i] * d[0] + lastView[4 + i] * d[1] + lastView[8 + i] * d[2]) * k;
                    }
                }
            }
            Remember(view, proj, pos, frame, now);

            const float e = 1.f - std::exp(-dt * 22.f);
            for (int i = 0; i < 6; ++i) motion[i] += (target[i] - motion[i]) * e;

            p.xScale = p.lastXScale = std::fabs(proj[0]), p.yScale = p.lastYScale = std::fabs(proj[5]);
            p.natural = false;
            p.useDepth = true;
            p.thirdPerson = ThirdPerson();
            const float rot = std::sqrt(motion[0] * motion[0] + motion[1] * motion[1] + motion[2] * motion[2]);
            const float move = std::fabs(motion[3]) + std::fabs(motion[4]) + std::fabs(motion[5]);
            p.moving = rot > 2e-5f || (style == 2 && move > 1e-4f);
            // Rodrigues: the eased motion as a matrix again.
            const float ax = rot > 1e-9f ? motion[0] / rot : 0.f, ay = rot > 1e-9f ? motion[1] / rot : 0.f, az = rot > 1e-9f ? motion[2] / rot : 0.f;
            const float c = std::cos(rot), s = std::sin(rot), t = 1.f - c;
            const float r[9] = {t * ax * ax + c,      t * ax * ay - s * az, t * ax * az + s * ay, t * ax * ay + s * az, t * ay * ay + c,
                                t * ay * az - s * ax, t * ax * az - s * ay, t * ay * az + s * ax, t * az * az + c};
            memcpy(p.m, r, sizeof r);
            for (int i = 0; i < 3; ++i) p.t[i] = style == 2 ? motion[3 + i] : 0.f;
            Tags(view, proj, true);
            return p.moving || style == 1 || style == 3;
        }
        void OnDisable() override
        {
            Stop();
            NameTags::Want(false);
        }

    private:
        static bool ThirdPerson()
        {
#ifdef CLAWZ_HOST // tools/hosttest.cpp: 2 = the player seen in third person
            static const auto host = reinterpret_cast<int (*)(float*)>(GetProcAddress(GetModuleHandleW(nullptr), "HostActor"));
            float box[6];
            return host(box) == 2;
#else
            return Camera::ThirdPerson();
#endif
        }
        void Remember(const float* view, const float* proj, const World::Vec3& pos, unsigned frame, double now)
        {
            memcpy(lastView, view, sizeof lastView);
            lastXScale = std::fabs(proj[0]), lastYScale = std::fabs(proj[5]);
            lastPos = pos, lastFrame = frame, lastTime = now, hasLast = true;
        }

        // The last frame's motion as it is; the shader takes the way on the screen per refresh of the monitor (never less than
        // the frame). 50% = just that.
        bool Natural(const float* view, const float* proj, const World::Vec3& pos, unsigned frame, double now, float dt)
        {
            MotionBlur::CameraParams& p = s_blurParams;
            p.moving = false;
            p.natural = p.useDepth = true;
            p.strength = std::max(RefreshTime(now) / dt, 1.f) * settings[1].value / 50.f;
            p.xScale = std::fabs(proj[0]), p.yScale = std::fabs(proj[5]);
            if (hasLast)
            {
                static const float sign[3] = {1.f, 1.f, -1.f};
                const float d[3] = {pos.x - lastPos.x, pos.y - lastPos.y, pos.z - lastPos.z};
                for (int i = 0; i < 3; ++i)
                {
                    for (int j = 0; j < 3; ++j)
                    {
                        p.m[i * 3 + j] = sign[i] * sign[j] * (lastView[i] * view[j] + lastView[4 + i] * view[4 + j] + lastView[8 + i] * view[8 + j]);
                        p.axes[i * 3 + j] = sign[i] * view[j * 4 + i];
                    }
                    p.t[i] = sign[i] * (lastView[i] * d[0] + lastView[4 + i] * d[1] + lastView[8 + i] * d[2]);
                }
                p.lastXScale = lastXScale, p.lastYScale = lastYScale;
                const float turn = 0.5f * (std::fabs(p.m[7] - p.m[5]) + std::fabs(p.m[2] - p.m[6]) + std::fabs(p.m[3] - p.m[1]));
                const float move = std::fabs(d[0]) + std::fabs(d[1]) + std::fabs(d[2]), zoom = std::fabs(p.xScale / std::max(lastXScale, 1e-3f) - 1.f);
                const bool jump = p.m[0] + p.m[4] + p.m[8] < 1.72f || move > 8.f; // a teleport, respawn or perspective switch
                p.moving = !jump && (turn + zoom + move) * p.strength > 2e-5f;
            }
            Remember(view, proj, pos, frame, now);
            if (p.moving) Actors(pos), Tags(view, proj, false);
            return p.moving;
        }

        // The boxes of players, mobs and items near the camera, as wide as their models with arms and legs swinging. The ground
        // under them stays out.
        void Actors(const World::Vec3& camera)
        {
            MotionBlur::CameraParams& p = s_blurParams;
            struct Box { World::Vec3 lo, hi; float distance, grow; };
            static std::vector<Box> boxes;
            boxes.clear();
            const auto add = [&](const World::Vec3& lo, const World::Vec3& hi) {
                const float grow = hi.x - lo.x < 0.4f ? 0.15f : 0.3f;
                const World::Vec3 a = {lo.x - grow - camera.x, lo.y + 0.03f - camera.y, lo.z - grow - camera.z}, b = {hi.x + grow - camera.x, hi.y + 0.25f - camera.y, hi.z + grow - camera.z};
                const World::Vec3 m = (a + b) * 0.5f;
                boxes.push_back({a, b, m.x * m.x + m.y * m.y + m.z * m.z, grow - 0.02f});
            };
#ifdef CLAWZ_HOST // tools/hosttest.cpp: one player, 2 = seen in third person
            static const auto host = reinterpret_cast<int (*)(float*)>(GetProcAddress(GetModuleHandleW(nullptr), "HostActor"));
            float b[6];
            const int kind = host(b);
            p.thirdPerson = kind == 2;
            if (kind) add({b[0], b[1], b[2]}, {b[3], b[4], b[5]});
#else
            p.thirdPerson = Camera::ThirdPerson();
            const uintptr_t self = Game::LocalPlayer();
            for (const uintptr_t actor : World::Actors())
            {
                World::Vec3 lo, hi;
                if ((actor == self && !p.thirdPerson) || !World::ActorBox(actor, lo, hi) || hi.x - lo.x < 0.1f || hi.y - lo.y < 0.1f || World::Invisible(actor)) continue;
                add(lo, hi);
            }
#endif
            p.actors = static_cast<int>(std::min<size_t>(boxes.size(), MotionBlur::kMaxActors));
            std::partial_sort(boxes.begin(), boxes.begin() + p.actors, boxes.end(), [](const Box& a, const Box& b) { return a.distance < b.distance; });
            for (int i = 0; i < p.actors; ++i)
            {
                p.lo[i][0] = boxes[i].lo.x, p.lo[i][1] = boxes[i].lo.y, p.lo[i][2] = boxes[i].lo.z, p.lo[i][3] = boxes[i].grow;
                p.hi[i][0] = boxes[i].hi.x, p.hi[i][1] = boxes[i].hi.y, p.hi[i][2] = boxes[i].hi.z;
            }
        }

        // Third person: your own name tag stays in its place on the screen like your player, and in Natural the others' belong to
        // players and mobs that stay sharp.
        void Tags(const float* view, const float* proj, bool ownOnly)
        {
            MotionBlur::CameraParams& p = s_blurParams;
            p.tags = 0, p.ownTag = false;
            if (!p.thirdPerson) return;
            const std::vector<NameTags::Tag> tags = NameTags::Last();
            for (const bool own : {true, false})
                for (const NameTags::Tag& tag : tags)
                    if (tag.own == own && !(ownOnly && !own) && p.tags < MotionBlur::kMaxTags && NameTags::Corners(tag, view, proj, p.tag[p.tags]))
                        ++p.tags, p.ownTag |= own;
        }

        // Seconds per refresh of the monitor the game is on (looked up every few seconds).
        float RefreshTime(double now)
        {
            if (now < refreshChecked + 3.0) return refresh;
            refreshChecked = now;
            MONITORINFOEXW monitor = {};
            monitor.cbSize = sizeof monitor;
            DEVMODEW mode = {};
            mode.dmSize = sizeof mode;
            if (GetMonitorInfoW(MonitorFromWindow(Platform::Window(), MONITOR_DEFAULTTOPRIMARY), &monitor) &&
                EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
                refresh = 1.f / static_cast<float>(mode.dmDisplayFrequency);
            return refresh;
        }
        float refresh = 1.f / 60.f;
        double refreshChecked = -10.0;
        bool Still()
        {
            s_blurParams.moving = hasLast = false;
            for (float& v : motion) v = 0.f;
            return false;
        }
        void Stop()
        {
            State::motionBlur = 0.f;
            State::blurNeedsDepth = false;
            Still();
        }
        float motion[6] = {}; // eased: rotation (axis * angle), translation; right, up, forward
        float lastView[16] = {}, lastXScale = 1.f, lastYScale = 1.f;
        World::Vec3 lastPos{};
        unsigned lastFrame = 0;
        double lastTime = 0.0;
        bool hasLast = false;
    };
    MotionBlurModule* s_module;
}

bool PrepareMotionBlur() { return s_module && s_module->enabled && s_module->Prepare(); }
const MotionBlur::CameraParams& CurrentBlurParams() { return s_blurParams; }

Module* CreateMotionBlur()
{
    NameTags::Install();
    return s_module = new MotionBlurModule();
}
