// Coordinates: position, facing, speed and the matching Nether position.
#include "hudstyle.h"

namespace
{
    using namespace ModuleUtil;

    class Coordinates : public StyledHud
    {
    public:
        enum { kFacing, kFacingAs, kDegrees, kDecimals, kPlaces, kLayout, kNether, kSpeed };
        Coordinates() : StyledHud("Coordinates", "Your X / Y / Z position and facing direction", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Show facing direction", true));
            settings.push_back(Setting::MakeChoice("Direction as", 0, {"North", "N", "-Z"}).Under(kFacing).Descs({"The compass direction", "Its first letter", "The axis you're looking along"}));
            settings.push_back(Setting::MakeToggle("Show degrees", false).Under(kFacing));
            settings.push_back(Setting::MakeToggle("Show decimals", false));
            settings.push_back(Setting::MakeChoice("Decimals", 0, {"0.1", "0.12", "0.123"}).Under(kDecimals).Label("Precision"));
            settings.push_back(Setting::MakeChoice("Layout", 0, {"One line", "Rows"}));
            settings.push_back(Setting::MakeToggle("Show Nether position", false).Desc("X and Z divided by 8: where your portal comes out"));
            settings.push_back(Setting::MakeToggle("Show speed", false).Desc("Blocks per second over the ground"));
            AddStyle();
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            Game::Vec3 p;
            float yaw;
            const bool live = Game::PlayerPosition(p, yaw);
            if (!live)
            {
                if (!preview) return {0, 0};
                p = {128.f, 65.62f, -64.f}; // sample for the HUD editor
                yaw = 180.f;
            }
            const float feetY = p.y - 1.62f; // the player's position is at eye height (verified: 5.62 standing on y=4)
            char x[24], y[24], z[24], facing[32], nether[48], speed[24];
            auto number = [&](char(&out)[24], float v) {
                if (S(kDecimals).on) snprintf(out, sizeof out, "%.*f", S(kPlaces).choice + 1, v);
                else snprintf(out, sizeof out, "%d", static_cast<int>(std::floor(v)));
            };
            number(x, p.x), number(y, feetY), number(z, p.z);
            HudPart parts[8];
            int n = 0;
            parts[n++] = {"X", x};
            parts[n++] = {"Y", y};
            parts[n++] = {"Z", z};
            if (S(kFacing).on)
            {
                // Minecraft yaw: 0 = south (+Z), 90 = west (-X), 180 = north (-Z), 270 = east (+X).
                static const char* kNames[3][4] = {{"South", "West", "North", "East"}, {"S", "W", "N", "E"}, {"+Z", "-X", "-Z", "+X"}};
                const char* name = kNames[std::clamp(S(kFacingAs).choice, 0, 2)][static_cast<int>(std::floor(yaw / 90.f + 0.5f)) & 3];
                if (S(kDegrees).on) snprintf(facing, sizeof facing, "%s %.0f\xC2\xB0", name, std::remainder(yaw, 360.f));
                else snprintf(facing, sizeof facing, "%s", name);
                parts[n++] = {"FACING", facing};
            }
            if (S(kNether).on)
            {
                snprintf(nether, sizeof nether, "%d, %d", static_cast<int>(std::floor(p.x / 8.f)), static_cast<int>(std::floor(p.z / 8.f)));
                parts[n++] = {"NETHER", nether};
            }
            if (S(kSpeed).on)
            {
                // From the position itself over a quarter of a second, so it is right whatever moves the player.
                const double now = Seconds();
                if (now - m_at >= 0.25)
                {
                    const float dt = static_cast<float>(now - m_at), dx = p.x - m_last.x, dz = p.z - m_last.z, d = std::sqrt(dx * dx + dz * dz);
                    m_speed = dt < 1.f && d < 60.f ? d / dt : 0.f; // else a teleport or the first look
                    m_last = p, m_at = now;
                }
                snprintf(speed, sizeof speed, "%.1f b/s", live ? m_speed : 5.6f);
                parts[n++] = {"SPEED", speed};
            }
            return Parts(dl, pos, parts, n, S(kLayout).choice == 1);
        }

    private:
        Game::Vec3 m_last{};
        double m_at = 0.0;
        float m_speed = 0.f;
    };
}

Module* CreateCoordinates() { return new Coordinates(); }
