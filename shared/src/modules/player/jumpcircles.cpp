// Jump Circles: expanding rings where you jump / land, drawn in the world pass; preview on a jumping model.
#include "common.h"
#include "doll.h"
#include "world.h"

namespace
{
    using namespace ModuleUtil;
    using World::Vec3;

    // ------------------------------------------------------------ Jump Circles
    class JumpCircles : public Module
    {
    public:
        JumpCircles() : Module("Jump Circles", "Expanding rings on the ground when you jump or land", Category::Player)
        {
            settings.push_back(Setting::MakeChoice("Trigger", 0, {"Jump", "Land", "Both"}));
            settings.push_back(Setting::MakeChoice("Style", 0, {"Ring", "Glow", "Filled"}));
            settings.push_back(Setting::MakeChoice("Color mode", 1, {"Rainbow", "Accent", "Custom"}));
            settings.push_back(Setting::MakeColor("Color", IM_COL32(120, 160, 255, 255)).Under(2, 2));
            settings.push_back(Setting::MakeColor("Color 2", IM_COL32(255, 120, 200, 255)).Under(2, 2));
            settings.push_back(Setting::MakeSlider("Radius", 1.2f, 0.4f, 3.f, "%.1f").In("SHAPE", "Radius"));
            settings.push_back(Setting::MakeSlider("Thickness", 0.12f, 0.03f, 0.5f, "%.2f").In("SHAPE", "Thickness"));
            settings.push_back(Setting::MakeSlider("Duration", 1.f, 0.3f, 3.f, "%.1fs").In("SHAPE", "Duration"));
            settings.push_back(Setting::MakeSlider("Opacity", 0.85f, 0.1f, 1.f, "%.2f"));
            settings.push_back(Setting::MakeChoice("Easing", 0, {"Ease out", "Linear", "Pop"}));
        }

        void OnDisable() override { m_circles.clear(); }

        void OnWorld() override
        {
            // Tick positions (this / last tick, eye level), not the frame-interpolated one: the
            // on-ground flag flips on the tick, and the interpolated height lags behind it, so jumps were missed.
            const uintptr_t p = Game::LocalPlayer();
            Vec3 eye, prev;
            if (!p || !World::ActorTickPos(p, eye, prev)) return;
            const bool ground = World::OnGround(p);
            const float now = Now();
            const int trigger = settings[0].choice;
            if (m_seen && ground != m_ground)
            {
                // Rising this tick = a jump (walking off an edge falls instead). Holding jump lands and jumps
                // again a tick later at the same spot, and the on-ground flag can flicker around a landing
                // (step-ups, slabs, server corrections): a landing only counts after 0.15 s in the air, and no
                // ring starts within 0.25 s of the previous one.
                const bool jumped = !ground && eye.y > prev.y + 0.001f;
                const bool landed = ground && now - m_leftGround > 0.15f;
                if (!ground) m_leftGround = now;
                if (((jumped && trigger != 1) || (landed && trigger != 0)) && now - m_lastRing > 0.25f)
                {
                    // Jump: from where we stood; landing: where we touch down.
                    const Vec3 at = landed ? Vec3{eye.x, eye.y - kEyeHeight, eye.z} : m_groundFeet;
                    if (m_circles.size() < 24) m_circles.push_back({at, now});
                    m_lastRing = now;
                }
            }
            if (ground) m_groundFeet = {eye.x, eye.y - kEyeHeight, eye.z};
            m_seen = true;
            m_ground = ground;

            const float duration = settings[7].value;
            m_circles.erase(std::remove_if(m_circles.begin(), m_circles.end(), [&](const Circle& c) { return now - c.start > duration; }),
                            m_circles.end());
            for (const Circle& c : m_circles) Draw(c, (now - c.start) / duration);
        }

    private:
        struct Circle
        {
            Vec3 feet;
            float start;
        };
        std::vector<Circle> m_circles;
        bool m_seen = false, m_ground = true;
        float m_leftGround = -10.f, m_lastRing = -10.f;
        Vec3 m_groundFeet{};

        float Grow(float t) const
        {
            switch (settings[9].choice)
            {
            case 1: return t;
            case 2: { // overshoot, then settle
                const float c = 1.70158f * 1.4f, u = t - 1.f;
                return 1.f + (c + 1.f) * u * u * u + c * u * u;
            }
            default: return Ease(t);
            }
        }

        void Draw(const Circle& c, float t)
        {
            Rings(c.feet + Vec3{0.f, 0.02f, 0.f}, t, // just above the ground (no z-fighting)
                  [](const Vec3& a, const Vec3& b, const Vec3& cc, const Vec3& d, ImU32 ca, ImU32 cb, ImU32 c3, ImU32 cd) {
                      World::Quad(a, b, cc, d, ca, cb, c3, cd);
                  });
        }

        // A circle `t` (0..1) into its life around `center` (metres), as quads.
        template <class Quad>
        void Rings(const Vec3& center, float t, Quad&& quad) const
        {
            const int style = settings[1].choice, mode = settings[2].choice;
            const float r = settings[5].value * Grow(t), thick = settings[6].value;
            const float fade = settings[8].value * std::pow(1.f - t, 1.6f);
            constexpr int kSeg = 72;
            auto color = [&](float u, float a) { return ModeColor(mode, u, settings[3].color, settings[4].color, a); };
            auto ring = [&](float inner, float outer, float aIn, float aOut) {
                inner = std::max(inner, 0.f);
                for (int i = 0; i < kSeg; ++i)
                {
                    const float u0 = static_cast<float>(i) / kSeg, u1 = static_cast<float>(i + 1) / kSeg;
                    const float a0 = u0 * 2.f * kPi, a1 = u1 * 2.f * kPi;
                    const Vec3 d0{std::cos(a0), 0.f, std::sin(a0)}, d1{std::cos(a1), 0.f, std::sin(a1)};
                    quad(center + d0 * inner, center + d1 * inner, center + d1 * outer, center + d0 * outer, color(u0, aIn),
                         color(u1, aIn), color(u1, aOut), color(u0, aOut));
                }
            };
            switch (style)
            {
            case 1: // glow: solid core with soft edges on both sides
                ring(r - thick, r - thick * 0.25f, 0.f, fade);
                ring(r - thick * 0.25f, r + thick * 0.25f, fade, fade);
                ring(r + thick * 0.25f, r + thick, fade, 0.f);
                break;
            case 2: // filled disc, brighter towards the rim
                ring(0.f, r - thick * 0.5f, fade * 0.12f, fade * 0.45f);
                ring(r - thick * 0.5f, r, fade, fade);
                break;
            default: ring(r - thick * 0.5f, r + thick * 0.5f, fade, fade); break;
            }
        }

    public:
        // ---- preview: a model jumping on a loop (click = jump now), circles per the trigger setting.
        bool HasPreview() const override { return true; }
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            choices = {"1x", "2x", "4x", "6x"};
            def = 0;
            return "Zoom";
        }
        const char* PreviewHint(int) override { return "Click to jump"; }

        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput& in) override
        {
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            m_pTime += dt;
            constexpr float kAir = 0.6f; // vanilla jump: ~12 ticks in the air, 1.25 blocks high
            const int trigger = settings[0].choice;
            if (m_air < 0.f)
            {
                m_wait -= dt;
                if (in.clicked || m_wait <= 0.f)
                {
                    m_air = 0.f;
                    if (trigger != 1) m_pCircles.push_back(m_pTime);
                }
            }
            else if ((m_air += dt) >= kAir)
            {
                m_air = -1.f, m_wait = 1.1f;
                if (trigger != 0) m_pCircles.push_back(m_pTime);
            }
            const float duration = settings[7].value;
            m_pCircles.erase(std::remove_if(m_pCircles.begin(), m_pCircles.end(), [&](float s) { return m_pTime - s > duration; }),
                             m_pCircles.end());

            // Small model so a 3 m circle still fits; feet a bit below the centre. Zoomed in, the model
            // grows around its feet (they stay put), so the legs and the rings fill the box.
            static const float kZoom[] = {1.f, 2.f, 4.f, 6.f};
            const float zoom = kZoom[std::clamp(option, 0, 3)];
            const float side = std::min(b.x - a.x, b.y - a.y), box = side * 0.5f * zoom;
            const float cx = (a.x + b.x) * 0.5f, cy = (a.y + b.y) * 0.5f + side * 0.02f;
            ImVec2 ra{cx - box * 0.5f, cy - box * 0.5f}, rb{cx + box * 0.5f, cy + box * 0.5f};
            Doll::Pose pose;
            pose.yaw = -30.f + std::sin(m_pTime * 0.4f) * 20.f;
            pose.pitch = 24.f;
            const float u = m_air >= 0.f ? m_air / kAir : 0.f;
            pose.lift = 4.f * 1.25f * (32.f / 1.8f) * u * (1.f - u); // parabola, 1.25 m
            pose.swing = m_air >= 0.f ? 6.f : std::sin(m_pTime * 2.2f) * 3.f;
            Doll::Pose ground = pose;
            ground.lift = 0.f;
            if (zoom > 1.f)
            {
                // Where the feet are at 1x: shift the zoomed model so its feet land there (a bit higher
                // when zoomed, so the near half of the rings stays in view).
                const float box1 = side * 0.5f;
                const float feet1 = Doll::Layout({cx - box1 * 0.5f, cy - box1 * 0.5f}, {cx + box1 * 0.5f, cy + box1 * 0.5f}, ground).Project(0, 0, 0).y;
                const float target = feet1 - side * 0.12f * std::min(zoom - 1.f, 1.f);
                const float dy = target - Doll::Layout(ra, rb, ground).Project(0, 0, 0).y;
                ra.y += dy, rb.y += dy;
            }
            const Doll::Frame f = Doll::Layout(ra, rb, ground);
            const float k = f.PixelsPerMetre();

            struct Q { ImVec2 p[4]; ImU32 c[4]; };
            std::vector<Q> back, front;
            auto quad = [&](const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3, ImU32 c0, ImU32 c1, ImU32 c2, ImU32 c3) {
                float z0, z1, z2, z3;
                Q q{{f.Project(p0.x * k, 0.f, p0.z * k, &z0), f.Project(p1.x * k, 0.f, p1.z * k, &z1), f.Project(p2.x * k, 0.f, p2.z * k, &z2),
                     f.Project(p3.x * k, 0.f, p3.z * k, &z3)},
                    {c0, c1, c2, c3}};
                (z0 + z1 + z2 + z3 < 0.f ? back : front).push_back(q);
            };
            for (float s : m_pCircles) Rings(Vec3{}, (m_pTime - s) / duration, quad);
            auto draw = [&](const std::vector<Q>& qs) {
                for (const Q& q : qs) ColorQuad(dl, q.p[0], q.p[1], q.p[2], q.p[3], q.c[0], q.c[1], q.c[2], q.c[3]);
            };
            draw(back);
            if (const Doll::Skin skin = Doll::PreviewSkin(0); skin.tex) Doll::Draw(dl, ra, rb, skin, pose, 0);
            draw(front);
        }

    private:
        std::vector<float> m_pCircles;
        float m_pTime = 0.f, m_air = -1.f, m_wait = 0.5f;
    };
}

Module* CreateJumpCircles() { return new JumpCircles(); }
