// Coordinates: position, facing and dimension.
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Coordinates
    class Coordinates : public Module
    {
    public:
        Coordinates() : Module("Coordinates", "Your X / Y / Z position and facing direction", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Show facing direction", true));
            settings.push_back(Setting::MakeToggle("Show decimals", false));
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            Game::Vec3 p;
            float yaw;
            if (!Game::PlayerPosition(p, yaw))
            {
                if (!preview) return {0, 0};
                p = {128.f, 65.62f, -64.f}; // sample for the HUD editor
                yaw = 180.f;
            }
            const float feetY = p.y - 1.62f; // the player's position is at eye height (verified: 5.62 standing on y=4)
            char vx[24], vy[24], vz[24];
            if (S(1).on)
            {
                snprintf(vx, sizeof vx, "%.1f", p.x);
                snprintf(vy, sizeof vy, "%.1f", feetY);
                snprintf(vz, sizeof vz, "%.1f", p.z);
            }
            else
            {
                snprintf(vx, sizeof vx, "%d", (int)std::floor(p.x));
                snprintf(vy, sizeof vy, "%d", (int)std::floor(feetY));
                snprintf(vz, sizeof vz, "%d", (int)std::floor(p.z));
            }
            // Minecraft yaw: 0 = south (+Z), 90 = west (-X), 180 = north (-Z), 270 = east (+X).
            static const char* kDirs[] = {"South", "West", "North", "East"};
            const char* facing = kDirs[static_cast<int>(std::floor(yaw / 90.f + 0.5f)) & 3];

            // [X -102  Y 64  Z 165 | Facing North]
            ImFont* semi = Theme::Semi();
            const float h = 30.f, pad = 12.f, lsz = 12.f, vsz = 16.f;
            struct Part { const char* label; const char* value; };
            const Part parts[] = {{"X", vx}, {"Y", vy}, {"Z", vz}};
            // Width mirrors the drawing below: pad, each "L value" + 14 gap, then the facing part (or pad).
            float w = pad;
            for (const Part& part : parts)
                w += semi->CalcTextSizeA(lsz, FLT_MAX, 0, part.label).x + 5.f + semi->CalcTextSizeA(vsz, FLT_MAX, 0, part.value).x + 14.f;
            if (S(0).on)
                w += 7.f + Theme::Regular()->CalcTextSizeA(13.f, FLT_MAX, 0, "Facing ").x + semi->CalcTextSizeA(14.f, FLT_MAX, 0, facing).x + pad;
            else
                w += pad - 14.f;
            ImVec2 a = pos, b = {pos.x + w, pos.y + h};
            dl->AddRectFilled(a, b, Theme::kHudBg, 8.f);
            dl->AddRect(a, b, Theme::kHudBorder, 8.f);
            float x = pos.x + pad;
            for (const Part& part : parts)
            {
                ImVec2 ls = semi->CalcTextSizeA(lsz, FLT_MAX, 0, part.label), vs = semi->CalcTextSizeA(vsz, FLT_MAX, 0, part.value);
                dl->AddText(semi, lsz, {x, pos.y + (h - ls.y) * 0.5f + 1}, Theme::Accent(), part.label);
                x += ls.x + 5.f;
                dl->AddText(semi, vsz, {x, pos.y + (h - vs.y) * 0.5f}, Theme::kText, part.value);
                x += vs.x + 14.f;
            }
            if (S(0).on)
            {
                dl->AddRectFilled({x - 7.f, pos.y + 8.f}, {x - 6.f, pos.y + h - 8.f}, IM_COL32(255, 255, 255, 28));
                x += 7.f;
                ImVec2 fs = Theme::Regular()->CalcTextSizeA(13.f, FLT_MAX, 0, "Facing ");
                dl->AddText(Theme::Regular(), 13.f, {x, pos.y + (h - fs.y) * 0.5f + 1}, Theme::kTextDim, "Facing ");
                ImVec2 ds = semi->CalcTextSizeA(14.f, FLT_MAX, 0, facing);
                dl->AddText(semi, 14.f, {x + fs.x, pos.y + (h - ds.y) * 0.5f}, Theme::kText, facing);
            }
            return {w, h};
        }
    };
}

Module* CreateCoordinates() { return new Coordinates(); }
