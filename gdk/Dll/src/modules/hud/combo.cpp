// Combo Counter: hits landed in a row. Player::attack(self, ret, target, cause, a4) by the local player
// marks the target and its hurt timer (Game::HurtTime, > 0 while the hit flash shows); the hit counts once
// that timer goes up shortly after, so hits on an invulnerable target or ones the server rejects don't
// count. Getting hurt yourself, or no landed hit for a while, ends the combo.
#include "hudstyle.h"
#include "sigs.h"

namespace
{
    using namespace ModuleUtil;

    constexpr double kHitWindow = 0.6; // attack -> hurt seen (ping)

    std::atomic<uintptr_t> s_target = 0; // last attacked actor
    std::atomic<int> s_targetHurt = 0;   // its hurt timer when attacked
    std::atomic<double> s_attackAt = -1.0;

    using AttackFn = void*(__fastcall*)(void* self, void* ret, void* target, void* cause, void* a4);
    AttackFn oAttack = nullptr;
    void* __fastcall hkAttack(void* self, void* ret, void* target, void* cause, void* a4)
    {
        if (target && reinterpret_cast<uintptr_t>(self) == Game::LocalPlayer())
        {
            s_targetHurt = Game::HurtTime(reinterpret_cast<uintptr_t>(target));
            s_target = reinterpret_cast<uintptr_t>(target);
            s_attackAt = Seconds();
        }
        return oAttack(self, ret, target, cause, a4);
    }

    class ComboCounter : public StyledHud
    {
    public:
        ComboCounter() : StyledHud("Combo Counter", "Hits landed on a player in a row, until you get hit", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Only during a combo", true).Descs({"Always shown, 0 between combos", "Hidden until you land a hit"}));
            settings.push_back(Setting::MakeSlider("Reset after", 2.5f, 1.f, 6.f, "%.1f s"));
            settings.push_back(Setting::MakeChoice("Label text", 0, {"COMBO", "HITS", "Combo"}));
            settings.push_back(Setting::MakeToggle("Show best", false).Desc("Your longest combo since the game started"));
            settings.push_back(Setting::MakeToggle("Pop on hit", true).Desc("The number swells for a moment on every hit"));
            AddStyle();
        }
        enum { kOnlyCombo, kReset, kLabelText, kBest, kPop };

        void OnDisable() override
        {
            m_combo = 0;
            m_shown = 0.f;
        }

        void OnFrame() override
        {
            const double now = Seconds();
            const uintptr_t local = Game::LocalPlayer();
            if (!local)
            {
                m_combo = 0;
                return;
            }
            const int hurt = Game::HurtTime(local);
            if (hurt > m_localHurt) m_combo = 0; // got hit
            m_localHurt = hurt;

            const uintptr_t target = s_target;
            if (target && now - s_attackAt < kHitWindow && Game::HurtTime(target) > s_targetHurt)
            {
                ++m_combo;
                m_best = std::max(m_best, m_combo);
                m_lastHit = now;
                m_pop = 1.f;
                s_target = 0;
            }
            else if (target && now - s_attackAt >= kHitWindow)
                s_target = 0;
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
            const ImVec2 pos{std::round((a.x + b.x - m_previewSize.x) * 0.5f), std::round((a.y + b.y - m_previewSize.y) * 0.5f)};
            if (m_previewShown > 0.f) m_previewSize = Draw(dl, pos, value, Ease(m_previewShown), m_previewPop);
        }

    private:
        ImVec2 Draw(ImDrawList* dl, ImVec2 p, int count, float a, float pop)
        {
            static const char* kLabels[] = {"COMBO", "HITS", "Combo"};
            char v[16], best[16];
            snprintf(v, sizeof v, "%d", count);
            snprintf(best, sizeof best, "%d", std::max(m_best, count));
            const HudPart parts[2] = {{kLabels[std::clamp(S(kLabelText).choice, 0, 2)], v}, {"BEST", best}};
            return Parts(dl, p, parts, S(kBest).on ? 2 : 1, false, a, S(kPop).on ? Ease(pop) : 0.f);
        }

        ImVec2 m_previewSize{};
        int m_best = 0;
        int m_combo = 0, m_localHurt = 0, m_shownCount = 0, m_previewCount = 1;
        double m_lastHit = 0.0;
        float m_shown = 0.f, m_pop = 0.f, m_previewTime = 0.f, m_previewShown = 0.f, m_previewPop = 0.f;
    };
}

Module* CreateComboCounter()
{
    Module* m = new ComboCounter();
    m->available = Hook(Sigs::Resolve(Sigs::PlayerAttack), &hkAttack, reinterpret_cast<void**>(&oAttack), "Actor::attack");
    return m;
}
