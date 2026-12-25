// Hitboxes: Java 1.8's F3 + B, 1:1 (RenderManager.renderDebugBoundingBox): white 1 px outline of the entity
// box; living entities also get a red box at eye height (eye +- 0.01) and a pure blue line 2 blocks along
// their look vector from the eyes. Invisible entities are skipped.
// Entities = what the game renders: LevelRendererPlayer +0x148 = std::map whose node value (+0x28) is the
// Entity* (LRP vtable +0x60 -> 0x1405AE250 walks it and calls EntityRenderDispatcher 0x14055D7B0 per node). Like the game, the position is interpolated
// between +0xA0 (previous) and +0x88 (current); rotation pitch/yaw +0xB8/+0xBC, previous +0xC0/+0xC4.
// Entity AABB +0x160 (min xyz) / +0x16C (max xyz) at the current position, eye height +0x1A4.
#include "common.h"
#include "packs.h"
#include "doll.h"

namespace
{
    using namespace ModuleUtil;
    using World::Vec3;

    constexpr ImU32 kWhite = IM_COL32(255, 255, 255, 255), kRed = IM_COL32(255, 0, 0, 255), kBlue = IM_COL32(0, 0, 255, 255);

    // Bedrock actor flag 5 = invisible (status flags int64 at +0x10 of synced-data item 0, like sneaking = 1).
    // Actor flags (synced data item 0): bit 5 invisible, 16 immobile (no AI: what server NPC and hologram
    // plugins set; normal mobs and players don't have it). 0 = flags never sent (server NPCs).
    uint64_t ActorFlags(uintptr_t e)
    {
        uintptr_t begin = 0, end = 0, item = 0;
        uint64_t flags = 0;
        if (Game::Read(e + 0xF0, begin) && Game::Read(e + 0xF8, end) && end > begin && Game::Read(begin, item) && item) Game::Read(item + 0x10, flags);
        return flags;
    }

    constexpr int kEdges[12][2] = {{0, 1}, {1, 5}, {5, 4}, {4, 0}, {2, 3}, {3, 7}, {7, 6}, {6, 2}, {0, 2}, {1, 3}, {5, 7}, {4, 6}};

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
            static void** vtPlayer = Game::FindVTable(".?AVPlayer@@");
            static void** vtLocal = Game::FindVTable(".?AVLocalPlayer@@");
            static void** vtRemote = Game::FindVTable(".?AVRemotePlayer@@");
            static void** vtServer = Game::FindVTable(".?AVServerPlayer@@");
            const uintptr_t lrp = Packs::LevelRendererPlayer(), self = Game::LocalPlayer();
            if (!lrp) return;
            // std::map at +0x148 (header node pointer): root = header->parent, value (Entity*) at node +0x28.
            uintptr_t header = 0, root = 0;
            if (!Game::Read(lrp + 0x148, header) || !header || !Game::Read(header + 8, root)) return;
            m_entities.clear();
            uintptr_t stack[64];
            int top = 0;
            if (root && root != header) stack[top++] = root;
            while (top > 0 && m_entities.size() < 4096)
            {
                const uintptr_t n = stack[--top];
                uint8_t nil = 1;
                if (!Game::Read(n + 0x19, nil) || nil) continue;
                uintptr_t left = 0, right = 0, e = 0;
                if (Game::Read(n + 0x28, e) && e) m_entities.push_back(e);
                if (Game::Read(n, left) && left && left != header && top < 63) stack[top++] = left;
                if (Game::Read(n + 0x10, right) && right && right != header && top < 63) stack[top++] = right;
            }
            // An entity can sit in the map more than once (the local player does).
            std::sort(m_entities.begin(), m_entities.end());
            m_entities.erase(std::unique(m_entities.begin(), m_entities.end()), m_entities.end());
            const float partial = World::PartialTick();
            const Vec3 cam = World::ViewPos();
            for (const uintptr_t e : m_entities)
            {
                void** vt = nullptr;
                if (!Game::Read(e, vt)) continue;
                const bool player = vt && (vt == vtPlayer || vt == vtLocal || vt == vtRemote || vt == vtServer);
                uint32_t flags = 0;
                const bool mob = !player && Game::Read(e + 0xEC, flags) && (flags & 2);
                if (player ? !S(kPlayers).on : mob ? !S(kMobs).on : !S(kOther).on) continue;
                const uint64_t actorFlags = ActorFlags(e);
                if (actorFlags & (1ull << 5)) continue; // invisible

                Vec3 cur, prev, mn, mx;
                float rot[4] = {}, eye = 0.f;
                if (!Game::Read(e + 0x88, cur) || !Game::Read(e + 0xA0, prev) || !Game::Read(e + 0x160, mn) || !Game::Read(e + 0x16C, mx) ||
                    !Game::Read(e + 0xB8, rot) || !Game::Read(e + 0x1A4, eye))
                    continue;
                const Vec3 size = mx - mn;
                if (!(size.x >= 0.f && size.y >= 0.f && size.z >= 0.f && size.x < 16.f && size.y < 16.f && size.z < 16.f)) continue;
                if (S(kRealOnly).on && e != self)
                {
                    // Holograms (floating lobby text) = entities shrunk to nothing; the smallest real
                    // ones (items, baby chickens) are ~0.25.
                    if (size.x < 0.1f || size.y < 0.1f) continue;
                    if (player && !Game::RealPlayer(e)) continue;
                    // Mob NPCs: immobile, or no flags at all (breadix's Evoker NPCs); spawned mobs always have
                    // some (breathing, climbing...).
                    if (mob && (!actorFlags || (actorFlags & (1ull << 16)))) continue;
                }
                Vec3 d = cur - prev;
                if (d.x * d.x + d.y * d.y + d.z * d.z > 64.f) prev = cur; // teleport / spawn
                const Vec3 shift = (prev + (cur - prev) * partial) - cur;   // box at the interpolated position
                mn = mn + shift, mx = mx + shift;
                // Your own box only when the camera is outside it (third person).
                if (e == self)
                {
                    const float g = 0.05f;
                    if (cam.x > mn.x - g && cam.x < mx.x + g && cam.y > mn.y - g && cam.y < mx.y + g && cam.z > mn.z - g && cam.z < mx.z + g) continue;
                }

                Box(mn, mx, kWhite);

                // Players: +0x1A4 (their position is at the eyes, 1.62); other mobs keep 0 there: Java's
                // default eye height, 85% of the box.
                if (!player || eye <= 0.f) eye = (mx.y - mn.y) * 0.85f;
                // Sneaking lowers the eyes (camera setup 0x1405BA7E0: -0.125 when vtable +0x250 is true),
                // not the position or the box.
                if ((player || mob) && Game::Sneaking(e)) eye -= 0.125f;
                const float eyeY = mn.y + std::clamp(eye, 0.f, mx.y - mn.y);
                if (!player && !mob) continue; // the eye box and look line are for living entities
                Box({mn.x, eyeY - 0.01f, mn.z}, {mx.x, eyeY + 0.01f, mx.z}, kRed);
                const float pitch = (rot[2] + (rot[0] - rot[2]) * partial) * kPi / 180.f;
                const float yaw = (rot[3] + (rot[1] - rot[3]) * partial) * kPi / 180.f;
                const Vec3 from = {(mn.x + mx.x) * 0.5f, eyeY, (mn.z + mx.z) * 0.5f};
                const Vec3 dir = {-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
                Line(from, from + dir * 2.f, kBlue);
            }
        }

        // ---- preview: a player model inside its hitbox
        bool HasPreview() const override { return true; }
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            choices = {"You", "Steve", "Alex"};
            def = 0;
            return "Model";
        }
        const char* PreviewHint(int option) override { return option == 0 && !m_ownSkin ? "Not in a world: Steve" : "Drag to turn"; }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput& in) override
        {
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            m_time += dt;
            if (in.dragX != 0.f) m_yaw += in.dragX * 0.7f, m_dragged = m_time;
            const float idle = m_time - m_dragged;
            if (idle > 3.f) m_yaw += dt * 22.f * std::min((idle - 3.f) * 0.5f, 1.f);

            const Doll::Skin skin = Doll::PreviewSkin(option);
            m_ownSkin = skin.own;
            if (!skin.tex) return;
            const float box = std::min(b.x - a.x, b.y - a.y) * 0.98f, cx = (a.x + b.x) * 0.5f, cy = (a.y + b.y) * 0.5f + box * 0.04f;
            const ImVec2 ra{cx - box * 0.5f, cy - box * 0.5f}, rb{cx + box * 0.5f, cy + box * 0.5f};
            Doll::Pose pose;
            pose.yaw = m_yaw;
            pose.pitch = 16.f;
            const Doll::Frame f = Doll::Layout(ra, rb, pose);
            const float k = f.PixelsPerMetre(), w = 0.3f * k, h = 1.8f * k, eye = 1.62f * k;

            // Lines split into behind / in front of the model (view z), drawn around it.
            struct Seg { ImVec2 p, q; ImU32 c; };
            std::vector<Seg> back, front;
            const float lw = S(kWidth).value;
            // Each line in short pieces, each sorted on its own: an edge passing beside the model goes
            // behind it where it is farther and in front where it is nearer.
            auto seg = [&](float x0, float y0, float z0, float x1, float y1, float z1, ImU32 c) {
                constexpr int kPieces = 8;
                for (int i = 0; i < kPieces; ++i)
                {
                    const float t0 = float(i) / kPieces, t1 = float(i + 1) / kPieces;
                    float za, zb;
                    Seg s{f.Project(x0 + (x1 - x0) * t0, y0 + (y1 - y0) * t0, z0 + (z1 - z0) * t0, &za),
                          f.Project(x0 + (x1 - x0) * t1, y0 + (y1 - y0) * t1, z0 + (z1 - z0) * t1, &zb), c};
                    (za + zb < 0.f ? back : front).push_back(s);
                }
            };
            const ImU32 col = kWhite;
            for (const auto& e : kEdges)
            {
                const int i = e[0], j = e[1];
                seg((i & 1) ? w : -w, (i & 2) ? h : 0.f, (i & 4) ? w : -w, (j & 1) ? w : -w, (j & 2) ? h : 0.f, (j & 4) ? w : -w, col);
            }
            const ImU32 r = kRed;
            seg(-w, eye, -w, w, eye, -w, r), seg(w, eye, -w, w, eye, w, r), seg(w, eye, w, -w, eye, w, r), seg(-w, eye, w, -w, eye, -w, r);
            seg(0.f, eye, 0.f, 0.f, eye, 2.f * k, kBlue); // the model faces +z

            for (const Seg& s : back) dl->AddLine(s.p, s.q, s.c, lw);
            Doll::Draw(dl, ra, rb, skin.tex, skin.height, skin.slim, pose, 0);
            for (const Seg& s : front) dl->AddLine(s.p, s.q, s.c, lw);
        }

    private:
        // A world-space line: a camera-facing strip about `Line width` px wide (depth tested).
        void Line(const Vec3& a0, const Vec3& b0, ImU32 col)
        {
            const Vec3 cam = World::ViewPos(), d = b0 - a0, mid = (a0 + b0) * 0.5f, to = mid - cam;
            Vec3 s = {d.y * to.z - d.z * to.y, d.z * to.x - d.x * to.z, d.x * to.y - d.y * to.x};
            const float len = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z), dl = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            if (len < 1e-6f || dl < 1e-6f) return;
            const float half = S(kWidth).value * 0.5f * 0.0014f * std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
            s = s * (half / len);
            const Vec3 cap = d * (half / dl), a = a0 - cap, b = b0 + cap;
            World::Quad(a - s, b - s, b + s, a + s, col, col, col, col);
        }

        void Box(const Vec3& mn, const Vec3& mx, ImU32 col)
        {
            const float g = 0.002f;
            Vec3 v[8];
            for (int i = 0; i < 8; ++i) v[i] = {(i & 1) ? mx.x + g : mn.x - g, (i & 2) ? mx.y + g : mn.y - g, (i & 4) ? mx.z + g : mn.z - g};
            for (const auto& e : kEdges) Line(v[e[0]], v[e[1]], col);
        }

        std::vector<uintptr_t> m_entities;
        float m_time = 0.f, m_yaw = -25.f, m_dragged = -10.f;
        bool m_ownSkin = false;
    };
}

Module* CreateHitboxes() { return new Hitboxes(); }
