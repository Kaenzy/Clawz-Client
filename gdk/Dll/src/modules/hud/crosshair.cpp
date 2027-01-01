// Custom Crosshair: drawn as an overlay; the vanilla one is hidden by skipping the HUD cursor renderer's
// render (its vtable slot 16, the function that loads textures/ui/cross_hair). Dynamic mode: the gap
// kicks open on attack clicks, and while drawing a bow it starts wide and closes as the bow charges
// (fully drawn = normal). Bow use: the held item is "bow" and Mob vtable 0x93 (getItemUseDuration)
// returns the remaining use ticks (max 72000); full charge after 20 ticks.
#include "common.h"
#include "clicks.h"
#include "sigs.h"
#include "centercrosshair.h"
#include "crosshairpixels.h"
#include "ui.h"

namespace
{
    using namespace ModuleUtil;

    // This Player vtable slot returns ItemInUseComponent::mDuration: ticks of use left.
    int SafeUseRemaining(uintptr_t player)
    {
        __try
        {
            using Fn = int(__fastcall*)(uintptr_t);
            return reinterpret_cast<Fn>((*reinterpret_cast<void***>(player))[Off::kItemUseDuration])(player);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
    }

    // How far the local player has drawn a bow: 0..1 (1 = fully drawn), -1 when not drawing one.
    float BowCharge()
    {
        const uintptr_t player = Game::LocalPlayer();
        char held[64];
        if (!player || !Game::HeldItem(held, sizeof held) || strcmp(held, "bow")) return -1.f;
        const int left = SafeUseRemaining(player);
        if (left <= 0 || left > 72000) return -1.f;
        return std::min((72000 - left) / 20.f, 1.f);
    }

    // ------------------------------------------------------------ Crosshair
    class Crosshair;
    Crosshair* s_crosshair;

    class Crosshair : public Module
    {
    public:
        Crosshair() : Module("Custom Crosshair", "Draws your own crosshair style, size and color", Category::Hud)
        {
            settings.push_back(Setting::MakeChoice("Style", 0, {"Cross", "Dot", "Circle", "Cross + Dot", "T-Shape", "My own"}));
            settings.push_back(Setting::MakeSlider("Pixel size", 2.f, 1.f, 6.f, "%.0f px"));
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
            pixels.Draw(CrosshairPixels::kCross, IM_COL32_WHITE);
        }
        enum { kStyle, kPixelSize, kSize, kGap, kThickness, kColor, kOutline, kHideVanilla, kMode, kSpread, kSpeed, kBow };
        static constexpr int kOwn = 5; // style
        bool Own() const { return settings[kStyle].choice == kOwn; }
        // With an empty drawing the game's own stays: nobody plays without any by accident.
        bool HidesVanilla() const { return enabled && settings[kHideVanilla].on && !(Own() && pixels.Empty()); }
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

        // The own drawing: a cross to begin with.
        CrosshairPixels pixels;
        bool drawn = false; // by the player
        bool SettingVisible(int i) const override { return i == kPixelSize ? Own() : !(Own() && i >= kSize && i <= kColor); }
        void AfterSetting(int i, float width) override
        {
            if (i == kStyle && Own() && Theme::Button("##editcrosshair", "Edit crosshair", 0xE70F /* pencil */, width)) Ui::s_crosshairOpen = true;
        }
        void WriteExtra(std::string& out) override { out += "x:pixels=" + pixels.Encode() + "\n"; } // one value: the settings sync takes over whole ones
        void ReadExtra(const char* what, const char* value) override
        {
            CrosshairPixels read;
            if (strcmp(what, "pixels") || !read.Decode(value)) return;
            CrosshairPixels start;
            start.Draw(CrosshairPixels::kCross, IM_COL32_WHITE);
            const bool own = !read.Empty() && read != start;
            if (drawn && !own) return; // a config made without a drawing doesn't take the player's away
            pixels = read;
            drawn |= own;
        }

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
            const int style = S(kStyle).choice;
            if (style == kOwn) return DrawOwn(dl, c, k, std::round(spread * S(kSpread).value / 100.f * k));
            const float size = S(kSize).value * k, th = S(kThickness).value * k, o = k;
            // Whole pixels so the bars stay crisp while the gap animates.
            const float gap = std::round(std::max(0.f, S(kGap).value + spread * S(kSpread).value / 100.f) * k);
            const ImU32 col = S(kColor).color;
            const bool outline = S(kOutline).on;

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
                float r = std::max(0.f, S(kGap).value + spread * S(kSpread).value / 100.f) * k + size * 0.5f;
                if (outline) dl->AddCircle(c, r, IM_COL32(0, 0, 0, 160), 48, th + 2 * o);
                dl->AddCircle(c, r, col, 48, th);
            }
        }

        // `open` = px the outer pixels move away from the middle (dynamic mode); the 3 x 3 in the middle stay.
        void DrawOwn(ImDrawList* dl, ImVec2 c, float k, float open)
        {
            const int n = pixels.size;
            const float s = S(kPixelSize).value * k;
            const ImVec2 at = {std::floor(c.x - n * s * 0.5f), std::floor(c.y - n * s * 0.5f)};
            const auto moved = [&](int x, int y) {
                const int dx = x - n / 2, dy = y - n / 2, ax = std::abs(dx), ay = std::abs(dy);
                if (open == 0.f || std::max(ax, ay) <= 1) return ImVec2{};
                return ImVec2{ax < ay ? 0.f : dx > 0 ? open : -open, ay < ax ? 0.f : dy > 0 ? open : -open};
            };
            const auto together = [&](int x, int y, int x2, int y2) {
                const ImVec2 a = moved(x, y), b = moved(x2, y2);
                return a.x == b.x && a.y == b.y;
            };
            const auto corner = [&](int x, int y) {
                const ImVec2 m = moved(x, y);
                return ImVec2{at.x + x * s + m.x, at.y + y * s + m.y};
            };
            if (S(kOutline).on) // on the empty sides only, so nothing lies over a pixel or twice on the same spot
                for (int y = 0; y < n; ++y)
                    for (int x = 0; x < n; ++x)
                    {
                        if (!pixels.At(x, y)) continue;
                        const ImVec2 p = corner(x, y), q = {p.x + s, p.y + s};
                        const auto side = [&](ImVec2 a, ImVec2 b) { dl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 160)); };
                        const auto open_ = [&](int nx, int ny) { return !pixels.At(nx, ny) || !together(x, y, nx, ny); };
                        const bool l = open_(x - 1, y), r = open_(x + 1, y), u = open_(x, y - 1), d = open_(x, y + 1);
                        if (l) side({p.x - k, p.y}, {p.x, q.y});
                        if (r) side({q.x, p.y}, {q.x + k, q.y});
                        if (u) side({p.x, p.y - k}, {q.x, p.y});
                        if (d) side({p.x, q.y}, {q.x, q.y + k});
                        if (l && u && open_(x - 1, y - 1)) side({p.x - k, p.y - k}, p);
                        if (r && u && open_(x + 1, y - 1)) side({q.x, p.y - k}, {q.x + k, p.y});
                        if (l && d && open_(x - 1, y + 1)) side({p.x - k, q.y}, {p.x, q.y + k});
                        if (r && d && open_(x + 1, y + 1)) side(q, {q.x + k, q.y + k});
                    }
            pixels.Rects(together, [&](int x0, int y0, int x1, int y1, ImU32 color) {
                const ImVec2 p = corner(x0, y0);
                dl->AddRectFilled(p, {p.x + (x1 - x0) * s, p.y + (y1 - y0) * s}, color);
            });
        }

    private:
        Spread m_spread, m_preview;
        float m_previewTime = 0.f;
        bool m_previewBow = false;
        unsigned m_clicks = 0;
    };

    // HudCursorRenderer::render (vtable slot 16) draws the vanilla crosshair (this, UI render context, ?,
    // control: size +0x48); Center Crosshair (centercrosshair.cpp) shifts it to the exact centre.
    using CursorRenderFn = void(__fastcall*)(void*, void*, void*, void*, void*, void*);
    CursorRenderFn oCursorRender;
    void __fastcall hkCursorRender(void* self, void* ctx, void* a3, void* a4, void* a5, void* a6)
    {
        if (s_crosshair && s_crosshair->HidesVanilla()) return;
        CenterCrosshairCall([&] { oCursorRender(self, ctx, a3, a4, a5, a6); }, reinterpret_cast<uintptr_t>(ctx), reinterpret_cast<uintptr_t>(a4));
    }
}

namespace OwnCrosshair
{
    CrosshairPixels& Pixels() { return s_crosshair->pixels; }
    void Changed() { s_crosshair->drawn = true; }
    Module& Owner() { return *s_crosshair; }
    bool Chosen() { return s_crosshair->Own(); }
    Setting& PixelSize() { return s_crosshair->settings[Crosshair::kPixelSize]; }
}

Module* CreateCrosshair()
{
    s_crosshair = new Crosshair();
    if (!Hook(Sigs::Resolve(Sigs::HudCursorRender), &hkCursorRender, reinterpret_cast<void**>(&oCursorRender), "HudCursorRenderer::render"))
        Log("crosshair: vanilla crosshair hook unavailable");
    return s_crosshair;
}
