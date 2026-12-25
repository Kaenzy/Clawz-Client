#include "doll.h"
#include "icons.h"
#include "game.h"
#include <string>
#include <algorithm>
#include <cmath>

namespace
{
    struct V3 { float x, y, z; };

    V3 RotX(V3 p, float a) { const float c = std::cos(a), s = std::sin(a); return {p.x, p.y * c - p.z * s, p.y * s + p.z * c}; }
    V3 RotY(V3 p, float a) { const float c = std::cos(a), s = std::sin(a); return {p.x * c + p.z * s, p.y, -p.x * s + p.z * c}; }
    V3 RotZ(V3 p, float a) { const float c = std::cos(a), s = std::sin(a); return {p.x * c - p.y * s, p.x * s + p.y * c, p.z}; }

    // A part: box min..max in model pixels (y up, the model faces +z), skin UV origin (u, v) of the
    // standard box layout, limb rotation about x through `pivot`.
    struct Part
    {
        V3 min, max;
        int u, v;
        float swing;
        V3 pivot;
    };

    constexpr float kRad = 3.14159265f / 180.f;
}

namespace Doll
{
    ImVec2 Draw(ImDrawList* dl, ImVec2 a, ImVec2 b, ImTextureID skin, int skinHeight, bool slim, const Pose& pose, ImU32 overlay)
    {
        const bool legacy = skinHeight == 32;
        const float aw = slim ? 3.f : 4.f;
        const float sw = pose.swing;
        // Legacy 64x32 skins have no separate left limbs: reuse the right ones.
        const Part parts[] = {
            {{-4, 24, -4}, {4, 32, 4}, 0, 0, 0, {}},                                                // head
            {{-4, 12, -2}, {4, 24, 2}, 16, 16, 0, {}},                                              // body
            {{-4 - aw, 12, -2}, {-4, 24, 2}, 40, 16, sw, {-4 - aw * 0.5f, 22, 0}},                  // right arm
            {{4, 12, -2}, {4 + aw, 24, 2}, legacy ? 40 : 32, legacy ? 16 : 48, -sw, {4 + aw * 0.5f, 22, 0}}, // left arm
            {{-4, 0, -2}, {0, 12, 2}, 0, 16, -sw, {-2, 12, 0}},                                     // right leg
            {{0, 0, -2}, {4, 12, 2}, legacy ? 0 : 16, legacy ? 16 : 48, sw, {2, 12, 0}},           // left leg
        };

        const float size = std::min(b.x - a.x, b.y - a.y);
        const float scale = size * 0.62f / 32.f;
        const ImVec2 c = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
        const float yaw = pose.yaw * kRad, pitch = pose.pitch * kRad, fall = pose.fall * 90.f * kRad;

        // Keep the model centred, standing (feet at y 0, 32 tall) or lying on its side after the roll.
        const float fs = std::sin(fall), ox = -16.f * fs, oy = -16.f + 10.f * fs;
        // model -> view: limb swing, death roll about the feet (body stays centred), knockback, view rotation.
        auto toView = [&](const Part& part, V3 p) {
            if (part.swing != 0.f)
            {
                V3 d = {p.x - part.pivot.x, p.y - part.pivot.y, p.z - part.pivot.z};
                d = RotX(d, part.swing * kRad);
                p = {d.x + part.pivot.x, d.y + part.pivot.y, d.z + part.pivot.z};
            }
            p = RotZ(p, -fall);
            p.x += ox;
            p.y += oy + pose.hop + pose.lift;
            p.z -= pose.hop * 0.6f;
            return RotX(RotY(p, yaw), pitch);
        };
        auto toScreen = [&](V3 v) { return ImVec2{c.x + v.x * scale, c.y - v.y * scale}; };

        // Shadow on the ground under the feet.
        {
            const ImVec2 sp = toScreen(RotX(RotY({0, oy - 6.f * fs, 0}, yaw), pitch));
            const float r = (7.f + 9.f * fs) * scale;
            dl->AddEllipseFilled(sp, {r, r * std::sin(pitch) + 2.f}, IM_COL32(0, 0, 0, std::clamp(int(70 - pose.hop * 12.f - pose.lift * 4.f), 15, 70)), 0.f, 32);
        }

        // Depth-sort the boxes (far first); convex boxes need no per-face sorting.
        int order[6] = {0, 1, 2, 3, 4, 5};
        float depth[6];
        for (int i = 0; i < 6; ++i)
        {
            const Part& p = parts[i];
            depth[i] = toView(p, {(p.min.x + p.max.x) * 0.5f, (p.min.y + p.max.y) * 0.5f, (p.min.z + p.max.z) * 0.5f}).z;
        }
        std::sort(order, order + 6, [&](int l, int r) { return depth[l] < depth[r]; });

        const float tw = 64.f, th = static_cast<float>(skinHeight);
        const ImDrawListFlags flags = dl->Flags;
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill; // feathered tint quads would double up along the seams
        Icons::PixelArt(dl);
        for (int oi = 0; oi < 6; ++oi)
        {
            const Part& p = parts[order[oi]];
            const float x0 = p.min.x, y0 = p.min.y, z0 = p.min.z, x1 = p.max.x, y1 = p.max.y, z1 = p.max.z;
            const float w = x1 - x0, h = y1 - y0, d = z1 - z0, u = static_cast<float>(p.u), v = static_cast<float>(p.v);
            struct Face { V3 tl, tr, br, bl; float u0, v0, u1, v1, light; };
            // Corners as seen from outside (top-left, top-right, bottom-right, bottom-left) and the
            // face's rect in the skin's box layout.
            const Face faces[] = {
                {{x0, y1, z1}, {x1, y1, z1}, {x1, y0, z1}, {x0, y0, z1}, u + d, v + d, u + d + w, v + d + h, 1.f},           // front
                {{x1, y1, z0}, {x0, y1, z0}, {x0, y0, z0}, {x1, y0, z0}, u + d + w + d, v + d, u + d + w + d + w, v + d + h, 0.86f}, // back
                {{x0, y1, z0}, {x0, y1, z1}, {x0, y0, z1}, {x0, y0, z0}, u, v + d, u + d, v + d + h, 0.78f},                   // right side (-x)
                {{x1, y1, z1}, {x1, y1, z0}, {x1, y0, z0}, {x1, y0, z1}, u + d + w, v + d, u + d + w + d, v + d + h, 0.78f},   // left side (+x)
                {{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}, u + d, v, u + d + w, v + d, 1.f},                     // top
                {{x0, y0, z1}, {x1, y0, z1}, {x1, y0, z0}, {x0, y0, z0}, u + d + w, v, u + d + w + w, v + d, 0.6f},            // bottom
            };
            for (const Face& f : faces)
            {
                ImVec2 s0 = toScreen(toView(p, f.tl)), s1 = toScreen(toView(p, f.tr)), s2 = toScreen(toView(p, f.br)),
                       s3 = toScreen(toView(p, f.bl));
                const float cross = (s1.x - s0.x) * (s2.y - s0.y) - (s1.y - s0.y) * (s2.x - s0.x);
                if (cross <= 0.f) continue; // facing away
                // Grow each quad by a fraction of a pixel so neighbouring faces leave no hairline gaps.
                const ImVec2 m = {(s0.x + s1.x + s2.x + s3.x) * 0.25f, (s0.y + s1.y + s2.y + s3.y) * 0.25f};
                auto grow = [&](ImVec2& q) {
                    const float dx = q.x - m.x, dy = q.y - m.y, len = std::sqrt(dx * dx + dy * dy);
                    if (len > 0.f) q = {q.x + dx / len * 0.4f, q.y + dy / len * 0.4f};
                };
                grow(s0), grow(s1), grow(s2), grow(s3);
                const int l = static_cast<int>(255 * f.light);
                dl->AddImageQuad(skin, s0, s1, s2, s3, {f.u0 / tw, f.v0 / th}, {f.u1 / tw, f.v0 / th}, {f.u1 / tw, f.v1 / th},
                                 {f.u0 / tw, f.v1 / th}, IM_COL32(l, l, l, 255));
                if (overlay >> IM_COL32_A_SHIFT) dl->AddQuadFilled(s0, s1, s2, s3, overlay);
            }
        }
        Icons::Smooth(dl);
        dl->Flags = flags;
        return toScreen(toView(parts[0], {0.f, 32.f, 0.f}));
    }

    Frame Layout(ImVec2 a, ImVec2 b, const Pose& pose)
    {
        const float size = std::min(b.x - a.x, b.y - a.y);
        return {{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f}, size * 0.62f / 32.f, pose.yaw * kRad, pose.pitch * kRad, -16.f, pose.lift};
    }

    ImVec2 Frame::Project(float x, float y, float z, float* viewZ) const
    {
        const V3 v = RotX(RotY({x, y + oy + lift, z}, yaw), pitch);
        if (viewZ) *viewZ = v.z;
        return {c.x + v.x * scale, c.y - v.y * scale};
    }

    Skin PreviewSkin(int model)
    {
        static double s_read = -10.0;
        static std::string s_pixels;
        static Skin s_own;
        Skin out;
        if (model == 0)
        {
            const double now = ImGui::GetTime();
            if (now - s_read > 2.0)
            {
                s_read = now;
                std::string px;
                int h = 0;
                bool slim = false;
                if (Game::PlayerSkin(px, h, slim))
                {
                    if (px != s_pixels) s_own.tex = Icons::FromPixels("player-skin", reinterpret_cast<const uint8_t*>(px.data()), 64, h);
                    s_pixels = std::move(px), s_own.height = h, s_own.slim = slim, s_own.own = true;
                }
                else s_pixels.clear();
            }
            if (!s_pixels.empty() && s_own.tex) return s_own;
        }
        out.slim = model == 2;
        out.tex = Icons::Texture(out.slim ? "vanilla/textures/entity/alex" : "vanilla/textures/entity/steve");
        return out;
    }
}
