// Hitboxes: Java 1.8's F3 + B: white outline of each entity's box; living entities also get a red box at
// eye height (eye +- 0.01) and a blue line 2 blocks along their look direction. Invisible entities are
// skipped. Entities = the client level's runtime actor list (World::Actors), drawn depth-tested through
// the game's renderer (World::BoxOutline / Line, 1 px lines like Java).
#include "common.h"
#include <set>
#include "camera.h"
#include "ecs.h"
#include "world.h"

namespace
{
    using namespace ModuleUtil;
    using World::Vec3;

    constexpr ImU32 kWhite = IM_COL32(255, 255, 255, 255), kRed = IM_COL32(255, 0, 0, 255), kBlue = IM_COL32(0, 0, 255, 255);

    // Type and flags from the actor's ECS components; false when they can't be read (actor going away
    // while the game thread changes the registry).
    bool ActorInfo(uintptr_t actor, int& type, bool& invisible, bool& immobile, bool& noFlags)
    {
        __try
        {
            const auto* t = Game::TryGet<Game::ActorTypeComponent>(actor);
            if (!t) return false;
            type = t->type;
            const auto* f = Game::TryGet<Game::ActorDataFlagComponent>(actor);
            invisible = f && f->Has(5);
            immobile = f && f->Has(16);
            noFlags = !f || !(f->bits[0] | f->bits[1] | f->bits[2]);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // What Hide NPCs decides from, once per actor: server NPCs can only be studied on a real server.
    void LogOnce(uintptr_t e, int type, float w, float h, bool immobile, bool noFlags)
    {
        static std::set<uintptr_t> seen;
        if (seen.size() >= 200 || !seen.insert(e).second) return;
        char user[64] = "", tag[128] = "";
        if (type == Game::kActorPlayer) Game::PlayerUsername(e, user, sizeof user); // only players have one
        Game::EntityName(e, tag, sizeof tag);
        Log("hitboxes: actor type %X box %.2fx%.2f immobile %d noflags %d listed %d user '%s' tag '%s'", type, w, h, immobile, noFlags, type == Game::kActorPlayer && Game::RealPlayer(e), user, tag);
    }

    class Hitboxes : public Module
    {
    public:
        enum { kPlayers, kMobs, kOther, kRealOnly, kWidth };
        Hitboxes() : Module("Hitboxes", "Shows entity hitboxes, like F3 + B in Java", Category::World)
        {
            settings.push_back(Setting::MakeToggle("Players", true).In("SHOW"));
            settings.push_back(Setting::MakeToggle("Mobs", true).In("SHOW"));
            settings.push_back(Setting::MakeToggle("Items and others", true).In("SHOW").Desc("Dropped items, arrows, boats, minecarts..."));
            settings.push_back(Setting::MakeToggle("Hide NPCs and holograms", true)
                                   .Desc("Players missing from the server's player list, and tiny floating-text entities"));
            settings.push_back(Setting::MakeSlider("Line width", 1.f, 1.f, 3.f, "%.1f px").Desc("Java draws 1 px lines"));
        }

        void OnWorld() override
        {
            const uintptr_t self = Game::LocalPlayer();
            // Your own box only when the camera is outside it (third person).
            const bool firstPerson = Camera::forcePerspective < 0 ? Camera::Perspective() == 0 : Camera::forcePerspective == 0;
            for (const uintptr_t e : World::Actors())
            {
                if (e == self && firstPerson) continue;
                int type = 0;
                bool invisible = false, immobile = false, noFlags = false;
                if (!ActorInfo(e, type, invisible, immobile, noFlags) || invisible) continue;
                const bool player = type == Game::kActorPlayer, mob = !player && (type & Game::kActorMobBit);
                if (player ? !S(kPlayers).on : mob ? !S(kMobs).on : !S(kOther).on) continue;

                Vec3 mn, mx, eyePos;
                if (!World::ActorBox(e, mn, mx) || !World::ActorEye(e, eyePos)) continue;
                if (S(kRealOnly).on && e != self)
                {
                    LogOnce(e, type, mx.x - mn.x, mx.y - mn.y, immobile, noFlags);
                    // Holograms = entities shrunk to nothing (the smallest real ones, items and baby chickens, are ~0.25);
                    // NPCs = players missing from the list, or mobs that are immobile / have no flags at all.
                    if (mx.x - mn.x < 0.1f || mx.y - mn.y < 0.1f) continue;
                    if (player && !Game::RealPlayer(e)) continue;
                    if (mob && (noFlags || immobile)) continue;
                }
                const float g = 0.002f; // just outside the model, like Java's
                Box({mn.x - g, mn.y - g, mn.z - g}, {mx.x + g, mx.y + g, mx.z + g}, kWhite);
                if (!player && !mob) continue; // the eye box and look line are for living entities

                // Players' position is at their eyes; other mobs' at their feet (Java: eyes at 85% of the box).
                const float eyeY = player ? std::clamp(eyePos.y, mn.y, mx.y) : mn.y + (mx.y - mn.y) * 0.85f;
                Box({mn.x, eyeY - 0.01f, mn.z}, {mx.x, eyeY + 0.01f, mx.z}, kRed);
                float pitch = 0.f, yaw = 0.f;
                if (!World::ActorRotation(e, pitch, yaw)) continue;
                pitch *= kPi / 180.f, yaw *= kPi / 180.f;
                const Vec3 from = {(mn.x + mx.x) * 0.5f, eyeY, (mn.z + mx.z) * 0.5f};
                const Vec3 dir = {-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
                Line(from, from + dir * 2.f, kBlue);
            }
        }

    private:
        // 1 px lines are the game's own; wider ones are camera-facing strips (depth tested).
        void Line(const Vec3& a0, const Vec3& b0, ImU32 col)
        {
            const float width = S(kWidth).value;
            if (width <= 1.01f) return World::Line(a0, b0, col);
            const Vec3 cam = World::ViewPos(), d = b0 - a0, mid = (a0 + b0) * 0.5f, to = mid - cam;
            Vec3 s = {d.y * to.z - d.z * to.y, d.z * to.x - d.x * to.z, d.x * to.y - d.y * to.x};
            const float len = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z), dl = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            if (len < 1e-6f || dl < 1e-6f) return;
            const float half = width * 0.5f * 0.0014f * std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
            s = s * (half / len);
            const Vec3 cap = d * (half / dl), a = a0 - cap, b = b0 + cap;
            World::Quad(a - s, b - s, b + s, a + s, col, col, col, col);
        }

        void Box(const Vec3& mn, const Vec3& mx, ImU32 col)
        {
            static constexpr int kEdges[12][2] = {{0, 1}, {1, 5}, {5, 4}, {4, 0}, {2, 3}, {3, 7}, {7, 6}, {6, 2}, {0, 2}, {1, 3}, {5, 7}, {4, 6}};
            Vec3 v[8];
            for (int i = 0; i < 8; ++i) v[i] = {(i & 1) ? mx.x : mn.x, (i & 2) ? mx.y : mn.y, (i & 4) ? mx.z : mn.z};
            for (const auto& e : kEdges) Line(v[e[0]], v[e[1]], col);
        }
    };
}

Module* CreateHitboxes()
{
    Module* m = new Hitboxes();
    m->available = World::Installed() && Camera::FovHooked();
    return m;
}
