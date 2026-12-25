// Block Overlay: custom outline and fill on the block you're looking at.
// LevelRendererPlayer::renderHitSelect @0x1405B5440 (lrp, BlockSource*, const BlockPos*, float, bool, bool)
// draws the vanilla selection; it runs exactly when the game shows one (block in reach, HUD visible).
// The hook takes the block from it: BlockSource::getBlockAndData @0x140B73540 (region, FullBlock* out,
// pos) -> id, Block::mBlocks[id] (the `lea rsi` in the hooked function), and the block's world-space
// box from Block vtable[7] (+0x38) getAABB(region, pos, AABB&, ...) = getVisualShape (+0x2F8) + pos,
// so slabs, stairs, fences etc. get their real shape. AABB: min xyz, max xyz, bool empty.
#include "common.h"
#include "icons.h"

namespace
{
    using namespace ModuleUtil;
    using World::Vec3;

    struct Box { Vec3 min, max; };
    std::atomic<double> s_seen = -10.0; // when the game last asked for a selection
    Box s_target{};                     // written on the render thread, read by OnWorld (a torn read lasts one frame)
    std::atomic<int> s_face = 1;        // facing of the targeted side (HitResult +0x3CC)

    using HitSelectFn = void(__fastcall*)(void* lrp, void* region, int* pos, float alpha, bool recurse, bool b);
    using GetBlockFn = uint8_t*(__fastcall*)(void* region, uint8_t* out, const int* pos);
    using GetAabbFn = float*(__fastcall*)(void* block, void* region, const int* pos, float* out, int, bool, int);
    HitSelectFn oHitSelect;
    GetBlockFn fnGetBlock;
    void** s_blocks; // Block::mBlocks[256]

    class BlockOverlay : public Module
    {
    public:
        enum
        {
            kOutline, kOutlineColor, kOutlineStyle, kWidth, kOutlineOpacity,
            kFill, kFillColor, kFillFaces, kFillOpacity, kPulse,
            kColorMode, kMovement, kSpeed, kHideVanilla
        };
        BlockOverlay() : Module("Block Overlay", "Custom outline and highlight on the block you're looking at", Category::World)
        {
            settings.push_back(Setting::MakeToggle("Outline", true).In("OUTLINE"));
            settings.push_back(Setting::MakeColor("Outline color", IM_COL32(255, 255, 255, 255)).Under(kOutline).In("OUTLINE"));
            settings.push_back(Setting::MakeChoice("Outline style", 0, {"Full", "Corners"}).Under(kOutline).In("OUTLINE"));
            settings.push_back(Setting::MakeSlider("Outline width", 2.f, 1.f, 6.f, "%.1f px").Under(kOutline).In("OUTLINE"));
            settings.push_back(Setting::MakeSlider("Outline opacity", 90.f, 5.f, 100.f, "%.0f%%").Under(kOutline).In("OUTLINE"));
            settings.push_back(Setting::MakeToggle("Fill", true).In("FILL"));
            settings.push_back(Setting::MakeColor("Fill color", IM_COL32(255, 255, 255, 255)).Under(kFill).In("FILL"));
            settings.push_back(Setting::MakeChoice("Fill faces", 0, {"Whole block", "Looked-at side"}).Under(kFill).In("FILL"));
            settings.push_back(Setting::MakeSlider("Fill opacity", 16.f, 2.f, 100.f, "%.0f%%").Under(kFill).In("FILL"));
            settings.push_back(Setting::MakeToggle("Pulse", false).Under(kFill).In("FILL"));
            settings.push_back(Setting::MakeChoice("Colors", 0, {"Custom", "Rainbow", "Theme"}).In("STYLE"));
            settings.push_back(Setting::MakeChoice("Movement", 0, {"Smooth", "Snap"}).In("STYLE"));
            settings.push_back(Setting::MakeSlider("Smooth speed", 5.f, 1.f, 10.f, "%.0f").Under(kMovement, 0).In("STYLE"));
            settings.push_back(Setting::MakeToggle("Hide vanilla selection", true).In("STYLE"));
        }

        bool HideVanilla() const { return enabled && settings[kHideVanilla].on; }

        // Outline / fill color at phase t (0..1 around the box); opacity from its slider (and the pulse).
        ImU32 Color(int which, float t) const
        {
            float alpha = settings[which == kOutlineColor ? kOutlineOpacity : kFillOpacity].value / 100.f;
            if (which == kFillColor && settings[kPulse].on) alpha *= 0.55f + 0.45f * std::sin(Now() * 4.f);
            switch (settings[kColorMode].choice)
            {
            case 1: return World::Rainbow(t + Now() * 0.25f, alpha);
            case 2: return ModeColor(1, t, 0, 0, alpha);
            default: return WithAlpha(settings[which].color | IM_COL32_A_MASK, alpha);
            }
        }
        bool FaceFilled(int face, int lookedAt) const { return settings[kFillFaces].choice == 0 || face == lookedAt; }
        // Outline pieces of the edge p..q: the whole edge, or a piece at each end ("Corners").
        template <class V, class F>
        void EdgeSegments(V p, V q, F&& draw) const
        {
            if (settings[kOutlineStyle].choice == 0) return draw(p, q);
            const float k = 0.28f;
            draw(p, p + (q - p) * k);
            draw(q - (q - p) * k, q);
        }

        // Box corners: index bits x (1), y (2), z (4). Faces in BlockPos facing order (0 down, 1 up,
        // 2 north -z, 3 south +z, 4 west -x, 5 east +x), corners seen from outside: bottom-left,
        // bottom-right, top-right, top-left (textures sit upright on the sides).
        static constexpr int kFaces[6][4] = {{0, 1, 5, 4}, {6, 7, 3, 2}, {1, 0, 2, 3}, {4, 5, 7, 6}, {0, 4, 6, 2}, {5, 1, 3, 7}};
        static constexpr int kEdges[12][2] = {{0, 1}, {1, 5}, {5, 4}, {4, 0}, {2, 3}, {3, 7}, {7, 6}, {6, 2}, {0, 2}, {1, 3}, {5, 7}, {4, 6}};

        void OnWorld() override
        {
            if (Seconds() - s_seen > 0.15)
            {
                m_has = false;
                return;
            }
            Box t = s_target;
            const float g = 0.003f; // just outside the faces: no z-fighting
            t.min = t.min - Vec3{g, g, g}, t.max = t.max + Vec3{g, g, g};
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            // Glide between nearby blocks only; a far jump (looking back from elsewhere) snaps.
            const Vec3 d = (t.min + t.max) * 0.5f - (m_box.min + m_box.max) * 0.5f;
            if (!m_has || settings[kMovement].choice == 1 || d.x * d.x + d.y * d.y + d.z * d.z > 16.f) m_box = t;
            else
            {
                const float e = 1.f - std::exp(-dt * (8.f + settings[kSpeed].value * 4.f));
                m_box.min = m_box.min + (t.min - m_box.min) * e;
                m_box.max = m_box.max + (t.max - m_box.max) * e;
            }
            m_has = true;
            const Vec3 a = m_box.min, b = m_box.max;
            Vec3 c[8];
            for (int i = 0; i < 8; ++i) c[i] = {(i & 1) ? b.x : a.x, (i & 2) ? b.y : a.y, (i & 4) ? b.z : a.z};
            if (settings[kFill].on)
            {
                const int face = s_face;
                for (int f = 0; f < 6; ++f)
                {
                    if (!FaceFilled(f, face)) continue;
                    const ImU32 k = Color(kFillColor, f / 6.f);
                    World::Quad(c[kFaces[f][0]], c[kFaces[f][1]], c[kFaces[f][2]], c[kFaces[f][3]], k, k, k, k);
                }
            }
            if (settings[kOutline].on)
            {
                const Vec3 cam = World::CameraPos();
                for (int i = 0; i < 12; ++i)
                {
                    const ImU32 k0 = Color(kOutlineColor, i / 12.f), k1 = Color(kOutlineColor, (i + 1) / 12.f);
                    EdgeSegments(c[kEdges[i][0]], c[kEdges[i][1]], [&](Vec3 p, Vec3 q) {
                        // Camera-facing strip, as wide in pixels at any distance.
                        const Vec3 mid = (p + q) * 0.5f, e = q - p, v = mid - cam;
                        Vec3 s = {e.y * v.z - e.z * v.y, e.z * v.x - e.x * v.z, e.x * v.y - e.y * v.x};
                        const float len = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z), el = std::sqrt(e.x * e.x + e.y * e.y + e.z * e.z);
                        if (len < 1e-6f || el < 1e-6f) return;
                        const float dist = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z), half = settings[kWidth].value * 0.5f * 0.0014f * dist;
                        s = s * (half / len);
                        // Square caps: the strips overlap at the corners instead of leaving a notch.
                        const Vec3 cap = e * (half / el);
                        p = p - cap, q = q + cap;
                        // Pull the strip toward the camera along the view rays (same place on screen): otherwise
                        // the half of it that lies inside the block is hidden by the depth test.
                        auto pull = [&](Vec3 x) { return x + (cam - x) * 0.02f; };
                        World::Quad(pull(p - s), pull(q - s), pull(q + s), pull(p + s), k0, k1, k1, k0);
                    });
                }
            }
        }

        // ---- preview: a block turning slowly, with the overlay on it
        bool HasPreview() const override { return true; }
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            choices = {"Stone", "Sandstone", "Wood", "Wool"};
            def = 0;
            return "Block";
        }
        const char* PreviewHint(int) override { return "Drag to turn"; }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput& in) override
        {
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            m_time += dt;
            if (in.dragX != 0.f) m_yaw += in.dragX * 0.6f, m_dragged = m_time;
            if (m_time - m_dragged > 2.f) m_yaw += dt * 18.f * std::min((m_time - m_dragged - 2.f) * 0.5f, 1.f);

            const float size = std::min(b.x - a.x, b.y - a.y) * 0.25f;
            const ImVec2 center{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
            const float yaw = m_yaw * kPi / 180.f, pitch = 30.f * kPi / 180.f;
            // Orthographic camera above the block looking down at it; z = depth (smaller = nearer).
            // Screen x is mirrored so the (right-handed) world isn't shown mirrored.
            struct P { ImVec2 s; float z; };
            auto project = [&](float x, float y, float z) {
                const float rx = x * std::cos(yaw) - z * std::sin(yaw), rz = x * std::sin(yaw) + z * std::cos(yaw);
                const float ry = y * std::cos(pitch) + rz * std::sin(pitch), d = rz * std::cos(pitch) - y * std::sin(pitch);
                return P{{center.x - rx * size, center.y - ry * size}, d};
            };
            P c[8];
            for (int i = 0; i < 8; ++i) c[i] = project((i & 1) ? 1.f : -1.f, (i & 2) ? 1.f : -1.f, (i & 4) ? 1.f : -1.f);
            // Minecraft's face shading: top 1, bottom 0.5, z sides 0.8, x sides 0.6.
            static const float light[6] = {0.5f, 1.f, 0.8f, 0.8f, 0.6f, 0.6f};
            static const float normal[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            std::vector<int> visible; // facing the viewer: the outward normal points toward the camera
            for (int f = 0; f < 6; ++f)
                if (project(normal[f][0], normal[f][1], normal[f][2]).z < -0.01f) visible.push_back(f); // not edge-on

            // Game textures per face: {bottom, top, sides} (an oak log's ends are its rings).
            static const char* kTextures[4][3] = {
                {"stone", "stone", "stone"},
                {"sandstone_bottom", "sandstone_top", "sandstone_normal"},
                {"log_oak_top", "log_oak_top", "log_oak"},
                {"wool_colored_white", "wool_colored_white", "wool_colored_white"},
            };
            const char* const* names = kTextures[std::clamp(option, 0, 3)];
            Icons::PixelArt(dl);
            for (int f : visible)
            {
                char path[96];
                snprintf(path, sizeof path, "vanilla/textures/blocks/%s", names[std::min(f, 2)]);
                ImTextureID tex = Icons::Texture(path);
                const int* v = kFaces[f];
                const int l = static_cast<int>(255 * light[f]);
                if (tex) dl->AddImageQuad(tex, c[v[0]].s, c[v[1]].s, c[v[2]].s, c[v[3]].s, {0, 1}, {1, 1}, {1, 0}, {0, 0}, IM_COL32(l, l, l, 255));
                else dl->AddQuadFilled(c[v[0]].s, c[v[1]].s, c[v[2]].s, c[v[3]].s, IM_COL32(l / 2, l / 2, l / 2, 255));
            }
            Icons::Smooth(dl);
            if (settings[kFill].on)
            {
                // No anti-aliased fringe: neighbouring faces' fringes overlap into bright lines along the
                // shared edges, and a face turned edge-on makes the fringe spike. Faces share exact corners.
                const ImDrawListFlags flags = dl->Flags;
                dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
                for (int f : visible)
                    if (FaceFilled(f, 1)) // the preview "looks at" the top
                        dl->AddQuadFilled(c[kFaces[f][0]].s, c[kFaces[f][1]].s, c[kFaces[f][2]].s, c[kFaces[f][3]].s, Color(kFillColor, f / 6.f));
                dl->Flags = flags;
            }
            if (settings[kOutline].on)
            {
                const float w = settings[kWidth].value; // same pixel width as in the world
                auto onVisibleFace = [&](int u, int v) {
                    for (int f : visible)
                        for (int e = 0; e < 4; ++e)
                        {
                            const int x = kFaces[f][e], y = kFaces[f][(e + 1) & 3];
                            if ((x == u && y == v) || (x == v && y == u)) return true;
                        }
                    return false;
                };
                bool corner[8] = {};
                for (int i = 0; i < 12; ++i)
                {
                    const int u = kEdges[i][0], v = kEdges[i][1];
                    if (!onVisibleFace(u, v)) continue; // hidden edge
                    corner[u] = corner[v] = true;
                    const ImU32 col = Color(kOutlineColor, i / 12.f);
                    EdgeSegments(c[u].s, c[v].s, [&](ImVec2 p, ImVec2 q) { dl->AddLine(p, q, col, w); });
                }
                // Round joints: thick lines meet cleanly at the corners.
                for (int i = 0; i < 8; ++i)
                    if (corner[i]) dl->AddCircleFilled(c[i].s, w * 0.5f, Color(kOutlineColor, i / 8.f), 12);
            }
        }

    private:
        Box m_box{};
        bool m_has = false;
        float m_yaw = 35.f, m_time = 0.f, m_dragged = -10.f;
    };
    BlockOverlay* s_overlay;

    // The block's world-space box; false if anything about the lookup looks wrong (never crash the game).
    bool BlockBox(void* region, const int* pos, float* box)
    {
        __try
        {
            uint8_t full[16] = {}; // FullBlock {id, data}; room to spare
            fnGetBlock(region, full, pos);
            void* block = s_blocks[full[0]];
            if (!block) return false;
            reinterpret_cast<GetAabbFn>((*reinterpret_cast<void***>(block))[7])(block, region, pos, box, 0, false, 0);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    void __fastcall hkHitSelect(void* lrp, void* region, int* pos, float alpha, bool recurse, bool b)
    {
        // The game also calls this while nothing is targeted, with the empty hit result's position (0,0,0):
        // only a block hit (Level +0x1450, HitResult type +0x3C8 == 0, BlockPos +0x3D0) is a selection.
        uintptr_t level = 0;
        int hit[4] = {-1};
        const bool isBlock = Game::Read(reinterpret_cast<uintptr_t>(lrp) + 0x1450, level) && level && Game::Read(level + 0x3C8, hit) &&
                             hit[0] == 0 && pos;
        if (!isBlock && pos)
        {
            static bool logged = false;
            if (!logged) logged = true, Log("blockoverlay: hit select without a block hit (type %d, pos %d %d %d)", hit[0], pos[0], pos[1], pos[2]);
        }
        if (s_overlay && s_overlay->enabled && region && pos && isBlock)
        {
            float box[8] = {};
            if (fnGetBlock && s_blocks && BlockBox(region, pos, box) && box[3] > box[0] && box[4] > box[1] && box[5] > box[2] &&
                box[3] - box[0] <= 2.f && box[4] - box[1] <= 2.f && box[5] - box[2] <= 2.f)
                s_target = {{box[0], box[1], box[2]}, {box[3], box[4], box[5]}};
            else // no usable shape: the block cell
                s_target = {{float(pos[0]), float(pos[1]), float(pos[2])}, {pos[0] + 1.f, pos[1] + 1.f, pos[2] + 1.f}};
            s_face = hit[1];
            s_seen = Seconds();
            if (s_overlay->HideVanilla()) return;
        }
        oHitSelect(lrp, region, pos, alpha, recurse, b);
    }
}

Module* CreateBlockOverlay()
{
    s_overlay = new BlockOverlay();
    uint8_t* p = Modules::FindPattern("40 53 55 56 57 48 81 EC 88 00 00 00 0F 29 74 24 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 68 "
                                      "48 8B DA 48 8B F9 48 8B CB 48 8D 54 24 50 0F 28 F3 49 8B E8 E8 ?? ?? ?? ?? 0F B6 44 24 50 48 8D 35");
    if (p)
    {
        // call rel32 at +0x34 (E8, rel at +0x35), lea rsi,[rip+rel32] at +0x3E (rel at +0x41).
        fnGetBlock = reinterpret_cast<GetBlockFn>(p + 0x39 + *reinterpret_cast<int32_t*>(p + 0x35));
        s_blocks = reinterpret_cast<void**>(p + 0x45 + *reinterpret_cast<int32_t*>(p + 0x41));
        Log("blockoverlay: getBlockAndData %p, mBlocks %p", fnGetBlock, s_blocks);
    }
    s_overlay->available = Hook(p, &hkHitSelect, reinterpret_cast<void**>(&oHitSelect), "LevelRendererPlayer::renderHitSelect");
    return s_overlay;
}
