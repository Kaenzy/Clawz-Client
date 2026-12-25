// Hit Color: recolors the hurt/death overlay (entity overlay color hook); preview = a player model being hit.
#include "common.h"
#include "doll.h"
#include "icons.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Hit Color
    // EntityShaderManager overlay color @ 0x1405CA640 (self, Color* out, Entity*): for mobs
    // (entity+0xEC bit 1) with hurtTime (+0xE6C) or deathTime (+0xE7C) > 0 it returns the entity's
    // hurt color. We replace exactly that case; creeper/TNT flashes and the white flash stay vanilla.
    class HitColor : public Module
    {
    public:
        HitColor() : Module("Hit Color", "Change the color and opacity of the damage tint on entities", Category::Render)
        {
            settings.push_back(Setting::MakeColor("Color", IM_COL32(255, 255, 255, 255)));
            settings.push_back(Setting::MakeSlider("Opacity", 45.f, 0.f, 100.f, "%.0f%%"));
            settings.push_back(Setting::MakeToggle("Include death animation", true));
        }
        bool Override(uint8_t* entity, float* color) const
        {
            const uint32_t c = settings[0].color; // IM_COL32 layout: R in the low byte
            auto paint = [&](float alpha) {
                color[0] = (c & 0xFF) / 255.f;
                color[1] = ((c >> 8) & 0xFF) / 255.f;
                color[2] = ((c >> 16) & 0xFF) / 255.f;
                color[3] = alpha;
            };
            // Fire-damage flash (first branch of the overlay function, any entity): R 0.8, G 0.15..0.3,
            // B 0, alpha pulsing up to 0.7. Recolor it and keep the pulse, scaled to our opacity.
            if (std::fabs(color[0] - 0.8f) < 1e-4f && color[1] >= 0.149f && color[1] <= 0.301f && color[2] == 0.f && color[3] > 0.f)
            {
                paint(std::clamp(color[3] / 0.7f, 0.f, 1.f) * settings[1].value / 100.f);
                return true;
            }
            uint32_t flags = 0;
            int hurt = 0, death = 0;
            if (!Game::Read(reinterpret_cast<uintptr_t>(entity) + 0xEC, flags) || !((flags >> 1) & 1)) return false; // not a mob
            if (!Game::Read(reinterpret_cast<uintptr_t>(entity) + 0xE6C, hurt) || !Game::Read(reinterpret_cast<uintptr_t>(entity) + 0xE7C, death))
                return false;
            if (hurt <= 0 && !(settings[2].on && death > 0)) return false;
            paint(settings[1].value / 100.f);
            return true;
        }

        // ---- preview: a player that gets hit on a loop (or on click); drag turns it.
        bool HasPreview() const override { return true; }
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            choices = {"You", "Steve", "Alex"};
            def = 0;
            return "Model";
        }
        const char* PreviewHint(int option) override { return option == 0 && !m_ownSkin ? "Not in a world: Steve" : "Click to hit"; }

        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput& in) override
        {
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            m_time += dt;

            const Doll::Skin skin = Doll::PreviewSkin(option);
            m_ownSkin = skin.own;
            const ImTextureID tex = skin.tex;
            const int skinH = skin.height;
            const bool slim = skin.slim;
            if (!tex) return;

            // Hits: one every 1.2 s; with the death animation on, every third one kills (fall 1 s,
            // lie 0.6 s, fade, respawn). A click hits now.
            const bool deaths = settings[2].on;
            if (m_death >= 0.f)
            {
                m_death += dt;
                if (m_death > 2.4f) m_death = -1.f, m_hits = 0, m_next = 0.8f, m_spawn = 0.f;
            }
            else
            {
                m_next -= dt;
                if (in.clicked || m_next <= 0.f)
                {
                    m_next = 1.2f;
                    if (deaths && ++m_hits >= 3) m_death = 0.f;
                    else m_hurt = 0.5f; // 10 ticks, like hurtTime
                }
            }
            m_hurt = std::max(m_hurt - dt, 0.f);
            m_spawn = std::min(m_spawn + dt * 3.f, 1.f);

            if (in.dragX != 0.f) m_yaw += in.dragX * 0.7f, m_dragged = m_time;
            const float sway = m_time - m_dragged > 3.f ? std::sin((m_time - m_dragged - 3.f) * 0.7f) * 30.f : 0.f;

            Doll::Pose pose;
            pose.yaw = m_yaw + sway;
            pose.swing = std::sin(m_time * 2.2f) * 4.f;
            const float hurtT = m_hurt / 0.5f; // 1 -> 0
            pose.hop = m_death < 0.f ? std::sin(hurtT * 3.14159f) * 1.6f : 0.f;
            float fade = m_spawn;
            if (m_death >= 0.f)
            {
                pose.fall = std::min(std::sqrt(m_death / 1.f * 1.6f), 1.f); // vanilla: sqrt(t * 1.6), capped
                pose.swing = 0.f;
                if (m_death > 1.6f) fade = 1.f - std::min((m_death - 1.6f) / 0.4f, 1.f);
            }
            if (fade <= 0.f) return;

            // Same color the hook gives the game: ours while hurt / dying (death only if included).
            const bool tinted = m_hurt > 0.f || m_death >= 0.f;
            const uint32_t c = settings[0].color;
            const int alpha = tinted ? static_cast<int>(255.f * settings[1].value / 100.f) : 0;
            const int start = dl->VtxBuffer.Size;
            Doll::Draw(dl, a, b, tex, skinH, slim, pose, (c & ~IM_COL32_A_MASK) | (ImU32(alpha) << IM_COL32_A_SHIFT));
            if (fade < 1.f)
                for (int i = start; i < dl->VtxBuffer.Size; ++i)
                {
                    ImU32& col = dl->VtxBuffer[i].col;
                    col = (col & ~IM_COL32_A_MASK) | (ImU32(((col >> IM_COL32_A_SHIFT) & 0xFF) * fade) << IM_COL32_A_SHIFT);
                }
        }

    private:
        float m_time = 0.f, m_next = 0.6f, m_hurt = 0.f, m_death = -1.f, m_spawn = 1.f, m_yaw = -25.f, m_dragged = -10.f;
        int m_hits = 0;
        bool m_ownSkin = false;
    };
    HitColor* s_hitColor;

    using OverlayColorFn = float*(__fastcall*)(void* self, float* out, uint8_t* entity);
    OverlayColorFn oOverlayColor;
    float* __fastcall hkOverlayColor(void* self, float* out, uint8_t* entity)
    {
        float* color = oOverlayColor(self, out, entity);
        if (s_hitColor && s_hitColor->enabled && color && entity) s_hitColor->Override(entity, color);
        return color;
    }
}

Module* CreateHitColor()
{
    s_hitColor = new HitColor();
    uint8_t* overlay = Modules::FindPattern(
        "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 50 41 8B 80 EC 01 00 00 49 8B D8 0F 29 7C 24 30 48 8B FA");
    s_hitColor->available = Hook(overlay, &hkOverlayColor, reinterpret_cast<void**>(&oOverlayColor), "entity overlay color");
    return s_hitColor;
}
