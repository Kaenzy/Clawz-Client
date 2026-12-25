// Custom Crosshair: drawn as an overlay; the vanilla one is hidden via HudCursorRenderer::render (vt 4).
// Dynamic mode: the gap kicks open on attack clicks, and while drawing a bow it starts wide and closes
// as the bow charges (fully drawn = normal). Bow use (from the FOV modifier 0x1404ADF90): in-use
// ItemInstance at Player +0x1470 (valid +0x1474, Item* +0x1480), compared against the global bow Item;
// ticks drawn = Item +0x80 (max use duration) - Player +0x14C0 (use ticks left); full charge at 20.
#include "common.h"
#include "clicks.h"

namespace
{
    using namespace ModuleUtil;

    uintptr_t* s_bowItem; // Item::mBow global

    // How far the local player has drawn a bow: 0..1 (1 = fully drawn), -1 when not drawing one.
    float BowCharge()
    {
        const uintptr_t player = Game::LocalPlayer();
        uintptr_t bow = 0, item = 0;
        uint8_t valid = 0;
        int maxTicks = 0, left = 0;
        if (!player || !s_bowItem || !Game::Read(reinterpret_cast<uintptr_t>(s_bowItem), bow) || !bow) return -1.f;
        if (!Game::Read(player + 0x1474, valid) || !valid || !Game::Read(player + 0x1480, item) || item != bow) return -1.f;
        if (!Game::Read(item + 0x80, maxTicks) || !Game::Read(player + 0x14C0, left)) return -1.f;
        const int ticks = maxTicks - left;
        if (ticks < 0 || ticks > 72000) return -1.f;
        return std::min(ticks / 20.f, 1.f);
    }

    // ------------------------------------------------------------ Crosshair
    class Crosshair;
    Crosshair* s_crosshair;

    class Crosshair : public Module
    {
    public:
        Crosshair() : Module("Custom Crosshair", "Draws your own crosshair style, size and color", Category::Hud)
        {
            settings.push_back(Setting::MakeChoice("Style", 0, {"Cross", "Dot", "Circle", "Cross + Dot", "T-Shape"}));
            settings.push_back(Setting::MakeSlider("Size", 7.f, 2.f, 20.f, "%.0f px"));
            settings.push_back(Setting::MakeSlider("Gap", 3.f, 0.f, 12.f, "%.0f px"));
            settings.push_back(Setting::MakeSlider("Thickness", 2.f, 1.f, 5.f, "%.0f px"));
            settings.push_back(Setting::MakeColor("Color", IM_COL32(255, 255, 255, 255), true));
            settings.push_back(Setting::MakeToggle("Outline", true));
            settings.push_back(Setting::MakeToggle("Hide vanilla crosshair", true));
            settings.push_back(Setting::MakeChoice("Mode", 0, {"Static", "Dynamic"})
                                   .Descs({"Always the same size", "Opens when you hit, and closes as you draw a bow"}));
            settings.push_back(Setting::MakeSlider("Spread", 100.f, 25.f, 250.f, "%.0f%%").Under(kMode, 1).In("DYNAMIC", "Spread"));
            settings.push_back(Setting::MakeSlider("Animation speed", 100.f, 25.f, 300.f, "%.0f%%").Under(kMode, 1).In("DYNAMIC", "Speed"));
            settings.push_back(Setting::MakeToggle("Bow precision", true).Under(kMode, 1).Desc("Wide when you start drawing, normal when fully drawn"));
        }
        enum { kMode = 7, kSpread, kSpeed, kBow };
        bool HidesVanilla() const { return enabled && settings[6].on; }
        bool Dynamic() const { return settings[kMode].choice == 1; }

        // Extra gap (px at Spread 100%) animated toward hits and bow charge.
        struct Spread
        {
            float value = 0.f, kick = 0.f;
            void Update(float dt, bool hit, float bowCharge, float speed)
            {
                if (hit) kick = 1.f;
                kick = std::max(0.f, kick - dt * 3.5f * speed);
                // Hit: quick pulse that eases back (smoothstep of the remaining kick).
                float target = kick * kick * (3.f - 2.f * kick) * 4.f;
                // Bow: arrow power (p² + 2p) / 3 like the game; the gap closes with it.
                if (bowCharge >= 0.f) target += 7.f * (1.f - (bowCharge * bowCharge + 2.f * bowCharge) / 3.f);
                // Opens fast, closes a bit slower; frame-rate independent.
                value += (target - value) * (1.f - std::exp(-dt * speed * (target > value ? 30.f : 14.f)));
            }
        };

        void OnDisable() override { Input::WantMouse(this, false); }
        void OnFrame() override
        {
            Input::WantMouse(this, Dynamic());
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            const unsigned clicks = Input::Clicks(0);
            const bool hit = Dynamic() && clicks != m_clicks && !State::open && !State::gameCursorVisible;
            m_clicks = clicks;
            m_spread.Update(dt, hit, Dynamic() && S(kBow).on ? BowCharge() : -1.f, S(kSpeed).value / 100.f);
        }

        void OnOverlay(ImDrawList* dl) override
        {
            if (State::gameCursorVisible || State::open) return; // in-world only
            Draw(dl, {std::floor(ImGui::GetIO().DisplaySize.x * 0.5f), std::floor(ImGui::GetIO().DisplaySize.y * 0.5f)}, 1.f,
                 Dynamic() ? m_spread.value : 0.f);
        }
        bool HasPreview() const override { return true; }
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            choices = {"1x", "2x", "4x"};
            def = 1;
            return "Zoom";
        }
        const char* PreviewHint(int option) override
        {
            if (Dynamic()) return m_previewBow ? "Drawing a bow" : "Hitting";
            return option == 0 ? "Actual size" : "Zoomed";
        }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput&) override
        {
            // Dynamic: the same animation as in game, on a loop: two hits, then a bow drawn and released.
            float spread = 0.f;
            if (Dynamic())
            {
                const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f), before = m_previewTime;
                m_previewTime = std::fmod(m_previewTime + dt, 5.f);
                const auto crossed = [&](float t) { return before < t && m_previewTime >= t; };
                const bool hit = crossed(0.3f) || crossed(1.f);
                const float t = m_previewTime;
                m_previewBow = S(kBow).on && t >= 2.f && t < 4.2f;
                const float charge = m_previewBow ? std::min((t - 2.f) / 1.f, 1.f) : -1.f;
                m_preview.Update(dt, hit, charge, S(kSpeed).value / 100.f);
                spread = m_preview.value;
            }
            Draw(dl, {std::floor((a.x + b.x) * 0.5f), std::floor((a.y + b.y) * 0.5f)}, option == 0 ? 1.f : option == 1 ? 2.f : 4.f, spread);
        }

        // `k` = zoom (1 = real size); everything, the outline included, scales with it.
        // `spread` = extra gap in px at Spread 100% (dynamic mode).
        void Draw(ImDrawList* dl, ImVec2 c, float k, float spread = 0.f)
        {
            const int style = S(0).choice;
            const float size = S(1).value * k, th = S(3).value * k, o = k;
            // Whole pixels so the bars stay crisp while the gap animates.
            const float gap = std::round(std::max(0.f, S(2).value + spread * S(kSpread).value / 100.f) * k);
            const ImU32 col = S(4).color;
            const bool outline = S(5).on;

            auto bar = [&](ImVec2 a, ImVec2 b) {
                if (outline) dl->AddRectFilled({a.x - o, a.y - o}, {b.x + o, b.y + o}, IM_COL32(0, 0, 0, 160));
                dl->AddRectFilled(a, b, col);
            };
            auto dot = [&]() {
                float r = std::max(th, 1.5f * k);
                if (outline) dl->AddCircleFilled(c, r + o, IM_COL32(0, 0, 0, 160), 24);
                dl->AddCircleFilled(c, r, col, 24);
            };
            const float h = th * 0.5f;
            if (style == 0 || style == 3 || style == 4)
            {
                if (style != 4) bar({c.x - h, c.y - gap - size}, {c.x + h, c.y - gap}); // up
                bar({c.x - h, c.y + gap}, {c.x + h, c.y + gap + size});                 // down
                bar({c.x - gap - size, c.y - h}, {c.x - gap, c.y + h});                 // left
                bar({c.x + gap, c.y - h}, {c.x + gap + size, c.y + h});                 // right
            }
            if (style == 1 || style == 3) dot();
            if (style == 2)
            {
                // The ring can move smoothly (anti-aliased anyway).
                float r = std::max(0.f, S(2).value + spread * S(kSpread).value / 100.f) * k + size * 0.5f;
                if (outline) dl->AddCircle(c, r, IM_COL32(0, 0, 0, 160), 48, th + 2 * o);
                dl->AddCircle(c, r, col, 48, th);
            }
        }

    private:
        Spread m_spread, m_preview;
        float m_previewTime = 0.f;
        bool m_previewBow = false;
        unsigned m_clicks = 0;
    };

    // HudCursorRenderer::render (vtable slot 4) draws the vanilla crosshair.
    using CursorRenderFn = void(__fastcall*)(void*, void*, void*, void*, void*);
    CursorRenderFn oCursorRender;
    void __fastcall hkCursorRender(void* self, void* ctx, void* a3, void* a4, void* a5)
    {
        if (s_crosshair && s_crosshair->HidesVanilla()) return;
        oCursorRender(self, ctx, a3, a4, a5);
    }
}

Module* CreateCrosshair()
{
    s_crosshair = new Crosshair();
    void** vtable = Game::FindVTable(".?AVHudCursorRenderer@@");
    if (!vtable || !Hook(vtable[4], &hkCursorRender, reinterpret_cast<void**>(&oCursorRender), "HudCursorRenderer::render"))
        Log("crosshair: vanilla crosshair hook unavailable");
    // FOV modifier: isUsingItem call, then `mov rax,[rbx+0x1480]; cmp [rip+mBow],rax`.
    if (uint8_t* p = Modules::FindPattern("E8 ?? ?? ?? ?? 84 C0 74 6E 48 8B 83 80 14 00 00 48 39 05"))
        s_bowItem = reinterpret_cast<uintptr_t*>(p + 0x17 + *reinterpret_cast<int32_t*>(p + 0x13));
    else
        Log("crosshair: bow item not found (no bow precision)");
    return s_crosshair;
}
