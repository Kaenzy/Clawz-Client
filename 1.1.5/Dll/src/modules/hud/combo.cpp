// Combo Counter: hits landed on players in a row. GameMode::attack @0x140A59E20 (gameMode, player,
// target; vtable slot 14 of GameMode and SurvivalMode, forwards to Player::attack) marks the target;
// the hit counts once that player's hurtTime (Mob +0xE6C) rises shortly after, so hits on an
// invulnerable target (still flashing red) or ones the server rejects don't count. Getting hurt
// yourself, or no landed hit for a while, ends the combo.
#include "common.h"
#include <unordered_map>

namespace
{
    using namespace ModuleUtil;

    constexpr int kHurtTime = 0xE6C;
    constexpr double kHitWindow = 0.6; // attack -> hurt seen (ping)

    std::atomic<uintptr_t> s_target = 0;  // last attacked entity
    std::atomic<double> s_attackAt = -1.0;

    using AttackFn = void(__fastcall*)(void* gameMode, void* player, void* target);
    AttackFn oAttack = nullptr;
    void __fastcall hkAttack(void* gameMode, void* player, void* target)
    {
        if (target && reinterpret_cast<uintptr_t>(player) == Game::LocalPlayer())
        {
            s_target = reinterpret_cast<uintptr_t>(target);
            s_attackAt = Seconds();
        }
        oAttack(gameMode, player, target);
    }

    class ComboCounter : public Module
    {
    public:
        ComboCounter() : Module("Combo Counter", "Hits landed on a player in a row, until you get hit", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Only during a combo", true).Descs({"Always shown, 0 between combos", "Hidden until you land a hit"}));
            settings.push_back(Setting::MakeSlider("Reset after", 2.5f, 1.f, 6.f, "%.1f s"));
            settings.push_back(Setting::MakeSlider("Background", 0.85f, 0.f, 1.f, "%.2f").In("STYLE", "Background"));
            settings.push_back(Setting::MakeSlider("Corner radius", 8.f, 0.f, 15.f, "%.0f").In("STYLE", "Radius"));
            settings.push_back(Setting::MakeToggle("Outline", true));
            settings.push_back(Setting::MakeColor("Outline color", IM_COL32(255, 255, 255, 40), true).Under(kOutline));
            settings.push_back(Setting::MakeChoice("Label color", 0, {"Accent", "Custom"}));
            settings.push_back(Setting::MakeColor("Color", IM_COL32(255, 120, 120, 255)).Under(kLabelMode, 1));
        }
        enum { kOnlyCombo, kReset, kBackground, kRadius, kOutline, kOutlineColor, kLabelMode, kLabelColor };

        void OnDisable() override
        {
            m_combo = 0;
            m_hurt.clear();
            m_shown = 0.f;
        }

        void OnFrame() override
        {
            const double now = Seconds();
            const uintptr_t local = Game::LocalPlayer();
            if (!local)
            {
                m_combo = 0;
                m_hurt.clear();
                return;
            }
            int hurt = 0;
            if (Game::Read(local + kHurtTime, hurt) && hurt > m_localHurt) m_combo = 0; // got hit
            m_localHurt = hurt;

            uintptr_t players[128];
            const int n = Game::Players(players, 128);
            const uintptr_t target = s_target;
            std::unordered_map<uintptr_t, int> seen;
            for (int i = 0; i < n; ++i)
            {
                if (players[i] == local || !Game::Read(players[i] + kHurtTime, hurt)) continue;
                auto it = m_hurt.find(players[i]);
                if (it != m_hurt.end() && hurt > it->second && players[i] == target && now - s_attackAt < kHitWindow)
                {
                    ++m_combo;
                    m_lastHit = now;
                    m_pop = 1.f;
                    s_target = 0;
                }
                seen[players[i]] = hurt;
            }
            m_hurt = std::move(seen); // players who left are dropped
            if (m_combo && now - m_lastHit > S(kReset).value) m_combo = 0;
        }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            // Fades out when the combo ends; the last number stays while it fades.
            const bool show = preview || m_combo > 0 || !S(kOnlyCombo).on;
            if (m_combo > 0) m_shownCount = m_combo;
            else if (!S(kOnlyCombo).on || preview) m_shownCount = 0;
            m_shown = Approach(m_shown, show ? 1.f : 0.f, show ? 10.f : 4.f);
            m_pop = Approach(m_pop, 0.f, 5.f);
            if (m_shown <= 0.f) return {0, 0};
            return Draw(dl, pos, preview && !m_shownCount ? 3 : m_shownCount, Ease(m_shown), m_pop);
        }

        // ---- preview: a combo building up, then ending.
        bool HasPreview() const override { return true; }
        const char* PreviewHint(int) override { return "Live style"; }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int, const PreviewInput&) override
        {
            const float last = m_previewTime;
            m_previewTime = std::fmod(m_previewTime + std::min(ImGui::GetIO().DeltaTime, 0.1f), 6.f);
            const int count = m_previewTime < 4.5f ? 1 + int(m_previewTime / 0.6f) : 0;
            if (count != int(last < 4.5f ? 1 + int(last / 0.6f) : 0) && count) m_previewPop = 1.f;
            if (count) m_previewCount = count;
            const bool show = count > 0 || !S(kOnlyCombo).on;
            m_previewShown = Approach(m_previewShown, show ? 1.f : 0.f, show ? 10.f : 4.f);
            m_previewPop = Approach(m_previewPop, 0.f, 5.f);
            const int value = count || S(kOnlyCombo).on ? m_previewCount : 0;
            const ImVec2 size = Size(value);
            const ImVec2 pos{std::round((a.x + b.x - size.x) * 0.5f), std::round((a.y + b.y - size.y) * 0.5f)};
            if (m_previewShown > 0.f) Draw(dl, pos, value, Ease(m_previewShown), m_previewPop);
        }

    private:
        static constexpr float kH = 30.f;

        ImVec2 Size(int count) const
        {
            char v[16];
            snprintf(v, sizeof v, "%d", count);
            const ImVec2 ls = Theme::Semi()->CalcTextSizeA(12.f, FLT_MAX, 0, "COMBO"), vs = Theme::Semi()->CalcTextSizeA(16.f, FLT_MAX, 0, v);
            return {12 + ls.x + 10 + vs.x + 12, kH};
        }

        ImVec2 Draw(ImDrawList* dl, ImVec2 p, int count, float a, float pop)
        {
            auto alpha = [&](ImU32 c, float k = 1.f) { return (c & 0x00FFFFFF) | (ImU32(((c >> 24) & 0xFF) * a * k) << 24); };
            char v[16];
            snprintf(v, sizeof v, "%d", count);
            const ImVec2 size = Size(count), q = {p.x + size.x, p.y + size.y};
            const float r = std::min(S(kRadius).value, kH * 0.5f);
            dl->AddRectFilled(p, q, alpha(IM_COL32(13, 13, 19, 255), S(kBackground).value), r);
            if (S(kOutline).on) dl->AddRect(p, q, alpha(S(kOutlineColor).color), r);
            const ImU32 label = S(kLabelMode).choice == 1 ? S(kLabelColor).color : Theme::Accent();
            ImFont* f = Theme::Semi();
            const ImVec2 ls = f->CalcTextSizeA(12.f, FLT_MAX, 0, "COMBO");
            dl->AddText(f, 12.f, {p.x + 12, p.y + (kH - ls.y) * 0.5f + 1}, alpha(label), "COMBO");
            // The number grows briefly on each new hit.
            const float vsz = 16.f * (1.f + 0.25f * Ease(pop));
            const ImVec2 vs = f->CalcTextSizeA(vsz, FLT_MAX, 0, v), base = f->CalcTextSizeA(16.f, FLT_MAX, 0, v);
            const float vx = p.x + 12 + ls.x + 10 + (base.x - vs.x) * 0.5f;
            dl->AddText(f, vsz, {vx, p.y + (kH - vs.y) * 0.5f}, alpha(Theme::kText), v);
            return size;
        }

        int m_combo = 0, m_localHurt = 0, m_shownCount = 0, m_previewCount = 1;
        double m_lastHit = 0.0;
        float m_shown = 0.f, m_pop = 0.f, m_previewTime = 0.f, m_previewShown = 0.f, m_previewPop = 0.f;
        std::unordered_map<uintptr_t, int> m_hurt; // player -> hurtTime last frame
    };
}

Module* CreateComboCounter()
{
    Module* m = new ComboCounter();
    void* attack = Modules::FindPattern("48 8B 41 10 4C 8B CA 80 B8 00 01 00 00 00 74 0D 41 8B 80 EC 00 00 00 D1 E8");
    m->available = Hook(attack, &hkAttack, reinterpret_cast<void**>(&oAttack), "GameMode::attack");
    return m;
}
