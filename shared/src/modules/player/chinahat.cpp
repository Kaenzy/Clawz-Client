// China Hat: translucent cone above the head, drawn in the world pass (world.cpp); preview on a model.
#include "common.h"
#include "camera.h"
#include "doll.h"
#include "world.h"
#include "version.h"

namespace
{
    using namespace ModuleUtil;
    using World::Vec3;

    // ------------------------------------------------------------ China Hat
    class ChinaHat : public Module
    {
    public:
        ChinaHat() : Module("China Hat", "A translucent cone hat above your head", Category::Player)
        {
            settings.push_back(Setting::MakeChoice("Color mode", 0, {"Rainbow", "Accent", "Custom"}));
            settings.push_back(Setting::MakeColor("Color", IM_COL32(120, 160, 255, 255)).Under(0, 2));
            settings.push_back(Setting::MakeColor("Color 2", IM_COL32(255, 120, 200, 255)).Under(0, 2));
            settings.push_back(Setting::MakeSlider("Opacity", 0.55f, 0.1f, 1.f, "%.2f"));
            settings.push_back(Setting::MakeSlider("Radius", 0.7f, 0.35f, 1.3f, "%.2f").In("SHAPE", "Radius"));
            settings.push_back(Setting::MakeSlider("Height", 0.3f, 0.1f, 0.8f, "%.2f").In("SHAPE", "Height"));
            settings.push_back(Setting::MakeSlider("Lift", 0.4f, 0.1f, 0.9f, "%.2f").In("SHAPE", "Lift"));
            settings.push_back(Setting::MakeToggle("Outline", true));
            settings.push_back(Setting::MakeToggle("Other players", false));
            settings.push_back(Setting::MakeToggle("Show in first person", false));
        }

        void OnWorld() override
        {
            const uintptr_t local = Game::LocalPlayer();
            if (!local) return;
            uintptr_t players[64];
            const int n = settings[8].on ? World::Players(players, 64) : 0;
            if (settings[9].on || Camera::ThirdPerson()) Draw(local);
            for (int i = 0; i < n; ++i)
                if (players[i] != local) Draw(players[i]);
            m_lastDraw = Now();
            if (m_crouch.size() > 64) m_crouch.clear();
        }

    private:
        std::unordered_map<uintptr_t, float> m_crouch; // 0..1 per drawn player
        float m_lastDraw = 0.f;

        void Draw(uintptr_t entity)
        {
            Vec3 eye;
            float pitch = 0.f, yaw = 0.f;
            if (!World::EntityPos(entity, eye) || !World::ActorRotation(entity, pitch, yaw)) return;
            // kHatDrop: the in-game head top against the preview doll's, which Lift is tuned for. Sneaking bends the head down; the eye doesn't move with it.
            float& crouch = m_crouch[entity];
            const float now = Now(), dt = std::clamp(now - m_lastDraw, 0.f, 0.1f);
            crouch += ((World::Sneaking(entity) ? 1.f : 0.f) - crouch) * (1.f - std::exp(-14.f * dt));
            Shape(eye + Vec3{0.f, -kHatDrop - 0.2f * crouch, 0.f}, -yaw / 360.f, // pattern turns with the head
                  [](const Vec3& a, const Vec3& b, const Vec3& c, ImU32 ca, ImU32 cb, ImU32 cc) { World::Triangle(a, b, c, ca, cb, cc); },
                  [](const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, ImU32 ca, ImU32 cb, ImU32 cc, ImU32 cd) {
                      World::Quad(a, b, c, d, ca, cb, cc, cd);
                  });
        }

        // kHatSaturation: the hat is translucent, a pale rainbow can wash out against the day sky.
        static ImU32 HatColor(int mode, float t, ImU32 c1, ImU32 c2, float alpha)
        {
            return mode == 0 ? Rainbow(t + Now() * 0.25f, alpha, kHatSaturation) : ModeColor(mode, t, c1, c2, alpha);
        }

        // The hat's geometry (metres) for a head whose eye is at `eye`: cone triangles + rim band quads.
        template <class Tri, class Quad>
        void Shape(const Vec3& eye, float turn, Tri&& tri, Quad&& quad) const
        {
            const int mode = settings[0].choice;
            const float alpha = settings[3].value, radius = settings[4].value, height = settings[5].value, lift = settings[6].value;
            const Vec3 base = eye + Vec3{0.f, lift, 0.f}, apex = base + Vec3{0.f, height, 0.f};
            constexpr int kSeg = 48;
            Vec3 prev{};
            ImU32 prevC = 0;
            for (int i = 0; i <= kSeg; ++i)
            {
                const float t = static_cast<float>(i) / kSeg, a = t * 2.f * kPi;
                const Vec3 rim = base + Vec3{std::cos(a) * radius, 0.f, std::sin(a) * radius};
                const ImU32 c = HatColor(mode, t + turn, settings[1].color, settings[2].color, alpha);
                if (i > 0)
                {
                    const ImU32 top = HatColor(mode, t - 0.5f / kSeg + turn, settings[1].color, settings[2].color, std::min(alpha * 1.25f, 1.f));
                    tri(apex, prev, rim, top, prevC, c);
                    if (settings[7].on) // thin bright rim band
                    {
                        const Vec3 d{0.f, -0.02f, 0.f};
                        const ImU32 e1 = WithAlpha(prevC | IM_COL32_A_MASK, 0.9f), e2 = WithAlpha(c | IM_COL32_A_MASK, 0.9f);
                        quad(prev, rim, rim + d, prev + d, e1, e2, e2, e1);
                    }
                }
                prev = rim;
                prevC = c;
            }
        }

    public:
        // ---- preview: the hat on a player model (your skin), turning; drag turns it.
        bool HasPreview() const override { return true; }
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            choices = {"You", "Steve", "Alex"};
            def = 0;
            return "Model";
        }
        const char* PreviewHint(int option) override { return option == 0 && !m_ownSkin ? kNoSkinHint : "Drag to turn"; }

        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput& in) override
        {
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            m_time += dt;
            if (in.dragX != 0.f) m_yaw += in.dragX * 0.7f, m_dragged = m_time;
            const float idle = m_time - m_dragged;
            if (idle > 3.f) m_yaw += dt * 22.f * std::min((idle - 3.f) * 0.5f, 1.f); // slow turntable after a while

            const Doll::Skin skin = Doll::PreviewSkin(option);
            m_ownSkin = skin.own;
            if (!skin.tex) return;
            // Model a bit smaller and lower than the box so a tall hat still fits above it.
            const float box = std::min(b.x - a.x, b.y - a.y) * 0.82f, cx = (a.x + b.x) * 0.5f, cy = (a.y + b.y) * 0.5f + box * 0.12f;
            const ImVec2 ra{cx - box * 0.5f, cy - box * 0.5f}, rb{cx + box * 0.5f, cy + box * 0.5f};
            Doll::Pose pose;
            pose.yaw = m_yaw;
            pose.pitch = 16.f;
            pose.swing = std::sin(m_time * 2.2f) * 4.f;
            const Doll::Frame f = Doll::Layout(ra, rb, pose);
            const float k = f.PixelsPerMetre();

            // Hat triangles split into behind / in front of the head, drawn around the model.
            struct Tri { ImVec2 p[3]; ImU32 c[3]; };
            std::vector<Tri> back, front;
            auto project = [&](const Vec3& v, float& z) { return f.Project(v.x * k, v.y * k, v.z * k, &z); };
            auto add = [&](const Vec3& p0, const Vec3& p1, const Vec3& p2, ImU32 c0, ImU32 c1, ImU32 c2) {
                float z0, z1, z2;
                Tri t{{project(p0, z0), project(p1, z1), project(p2, z2)}, {c0, c1, c2}};
                (z0 + z1 + z2 < 0.f ? back : front).push_back(t);
            };
            Shape(Vec3{0.f, kEyeHeight, 0.f}, 0.f, add,
                  [&](const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3, ImU32 c0, ImU32 c1, ImU32 c2, ImU32 c3) {
                      add(p0, p1, p2, c0, c1, c2);
                      add(p0, p2, p3, c0, c2, c3);
                  });
            auto draw = [&](const std::vector<Tri>& tris) {
                for (const Tri& t : tris) ColorTri(dl, t.p[0], t.p[1], t.p[2], t.c[0], t.c[1], t.c[2]);
            };
            draw(back);
            Doll::Draw(dl, ra, rb, skin, pose, 0);
            draw(front);
        }

    private:
        float m_time = 0.f, m_yaw = -25.f, m_dragged = -10.f;
        bool m_ownSkin = false;
    };
}

Module* CreateChinaHat() { return new ChinaHat(); }
