// Viewmodel and Swing (first-person hand, 1.26).
// - The hand pass (0x4c4400) pushes the world matrix, bobs / sways it, then calls ItemInHandRenderer::render
//   (this, BaseActorRenderContext* ctx, r8, flags) which draws the arm and the held item. Hooked: the top of
//   the world matrix stack is multiplied by the viewmodel transform for the call and put back afterwards.
//   ctx +0x28 = ScreenContext, +0x18 -> MatrixPtr block, world stack at +0x40 = MSVC deque<mat4> (one
//   matrix per block): map +0x48, map size +0x50, offset +0x58, size +0x60, dirty byte +0x78.
// - Mob::getCurrentSwingDuration (int(Mob*), 6 ticks plus haste / mining fatigue) for the swing speed.
#include "common.h"
#include "sigs.h"
#include "camera.h"
#include "handstretch.h"
#include <intrin.h>

namespace
{
    using namespace ModuleUtil;

    class Viewmodel : public Module
    {
    public:
        Viewmodel() : Module("Viewmodel", "Move, rotate and scale your hand and held item", Category::Player)
        {
            settings.push_back(Setting::MakeSlider("Position X", 0.f, -1.5f, 1.5f, "%.2f").In("POSITION", "X"));
            settings.push_back(Setting::MakeSlider("Position Y", 0.f, -1.5f, 1.5f, "%.2f").In("POSITION", "Y"));
            settings.push_back(Setting::MakeSlider("Position Z", 0.f, -1.5f, 1.5f, "%.2f").In("POSITION", "Z"));
            settings.push_back(Setting::MakeSlider("Rotation X", 0.f, -180.f, 180.f, "%.0f°").In("ROTATION", "X"));
            settings.push_back(Setting::MakeSlider("Rotation Y", 0.f, -180.f, 180.f, "%.0f°").In("ROTATION", "Y"));
            settings.push_back(Setting::MakeSlider("Rotation Z", 0.f, -180.f, 180.f, "%.0f°").In("ROTATION", "Z"));
            settings.push_back(Setting::MakeSlider("Scale", 1.f, 0.3f, 2.f, "%.2fx").In("SIZE", "Scale"));
        }

        // M = M * T * pivot * Ry * Rx * Rz * S * pivot^-1 (camera space: x right, y up, -z forward; rotation
        // and scale around the held item's usual spot, not the camera).
        void Apply(float* m) const
        {
            constexpr float kDeg = 3.14159265f / 180.f;
            const float x = settings[3].value * kDeg, y = settings[4].value * kDeg, z = settings[5].value * kDeg, s = settings[6].value;
            const float cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y), cz = std::cos(z), sz = std::sin(z);
            const float t[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, settings[0].value, settings[1].value, settings[2].value, 1};
            const float ry[16] = {cy, 0, -sy, 0, 0, 1, 0, 0, sy, 0, cy, 0, 0, 0, 0, 1};
            const float rx[16] = {1, 0, 0, 0, 0, cx, sx, 0, 0, -sx, cx, 0, 0, 0, 0, 1};
            const float rz[16] = {cz, sz, 0, 0, -sz, cz, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            const float sc[16] = {s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, 0, 0, 0, 1};
            const float px = 0.56f, py = -0.52f, pz = -0.72f;
            const float toPivot[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, px, py, pz, 1};
            const float fromPivot[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -px, -py, -pz, 1};
            float a[16];
            Mul4(t, toPivot, a);
            Mul4(a, ry, a);
            Mul4(a, rx, a);
            Mul4(a, rz, a);
            Mul4(a, sc, a);
            Mul4(a, fromPivot, a);
            Mul4(m, a, m);
        }
    };
    Viewmodel* s_viewmodel;

    // Swing styles replace the arm / item motion: Mob attack progress (now, previous tick) reads 0
    // during the hand render and the style's motion goes into the world matrix instead, on its own clock.
    using Off::kAttackAnim, Off::kAttackAnimPrev;

    class Swing : public Module
    {
    public:
        Swing() : Module("Swing", "Custom held-item swing animations and swing speed", Category::Player)
        {
            settings.push_back(Setting::MakeChoice("Style", 0, {"Vanilla", "Flux", "Exhibition", "Slide", "Push", "Spin"}));
            settings.push_back(Setting::MakeSlider("Strength", 1.f, 0.25f, 2.f, "%.2fx"));
            settings.push_back(Setting::MakeSlider("Speed", 1.f, 0.25f, 3.f, "%.2fx"));
        }
        int Duration(int ticks) const { return std::max(1, static_cast<int>(std::lround(ticks / settings[2].value))); }
        bool Styled() const { return enabled && settings[0].choice > 0; }
        double forceUntil = 0.0; // clawz.page swingtest: hold the motion at its middle

        // Same clock as 1.1.5: a game restart while ours still plays is queued, so held swings follow on seamlessly.
        float Progress(float f)
        {
            const double now = Seconds(), duration = 0.3 / settings[2].value;
            if (now < forceUntil) return 0.5f;
            const bool restarted = f > 0.f && (m_lastF <= 0.f || f < m_lastF - 0.05f);
            m_lastF = f;
            if (restarted)
            {
                if (m_start < 0.0) m_start = now; // from the start, f is already past it: sqrt easing would snap
                else m_queued = true;
            }
            if (m_start < 0.0) return 0.f;
            float t = float((now - m_start) / duration);
            if (t >= 1.f)
            {
                if (!m_queued || f <= 0.f) { m_start = -1.0, m_queued = false; return 0.f; }
                m_queued = false;
                m_start += duration * std::floor(t);
                t -= std::floor(t);
            }
            return std::max(t, 1e-4f);
        }

        void Motion(float f, float* r) const
        {
            const float k = settings[1].value;
            const float s = std::sin(std::sqrt(f) * kPi), s2 = std::sin(f * f * kPi);
            float t[16];
            Translation4(0, 0, 0, r);
            auto rot = [&](float deg, float x, float y, float z) { Rotation4(deg, x, y, z, t); Mul4(r, t, r); };
            auto move = [&](float x, float y, float z) { Translation4(x * k, y * k, z * k, t); Mul4(r, t, r); };
            switch (settings[0].choice)
            {
            case 1: // Flux: smooth diagonal chop
                rot(-s * 25.f * k, s * 0.5f, 1.f, 4.f);
                rot(-s * 50.f * k, 1.f, s / 3.f, 0.f);
                break;
            case 2: // Exhibition: deeper, tilted chop
                rot(-s * 27.5f * k, s * 0.5f, 0.f, 4.f);
                rot(-s * 45.f * k, 1.f, s * 0.5f, 0.f);
                break;
            case 3: // Slide: straight downward swipe
                move(0.f, -0.05f * s, 0.f);
                rot(-s2 * 10.f * k, 0.f, 1.f, 0.f);
                rot(-s * 55.f * k, 1.f, 0.f, 0.f);
                break;
            case 4: // Push: thrust forward
                move(0.f, 0.05f * s, -0.25f * s);
                rot(-s * 20.f * k, 1.f, 0.f, 0.f);
                break;
            default: // Spin: one full flip per swing
                rot(-f * 360.f, 1.f, 0.f, 0.f);
                break;
            }
        }

        // M = M * T(p) * rotY(45) * motion * rotY(-45) * T(-p), p = held-item spot.
        void Apply(float* m, float f) const
        {
            float r[16], t[16], x[16];
            Motion(f, r);
            Translation4(0.56f, -0.52f, -0.72f, x);
            Rotation4(45.f, 0.f, 1.f, 0.f, t);
            Mul4(x, t, x);
            Mul4(x, r, x);
            Rotation4(-45.f, 0.f, 1.f, 0.f, t);
            Mul4(x, t, x);
            Translation4(-0.56f, 0.52f, 0.72f, t);
            Mul4(x, t, x);
            Mul4(m, x, m);
        }

    private:
        double m_start = -1.0;
        float m_lastF = 0.f;
        bool m_queued = false;
    };
    Swing* s_swing;

    // The top matrix of a matrix stack (deque with one matrix per block), nullptr when unreadable.
    float* Top(uintptr_t stack)
    {
        uintptr_t map = 0, mapSize = 0, off = 0, size = 0, top = 0;
        if (!Game::Read(stack + 8, map) || !Game::Read(stack + 0x10, mapSize) || !Game::Read(stack + 0x18, off) || !Game::Read(stack + 0x20, size)) return nullptr;
        if (!map || !size || !mapSize || (mapSize & (mapSize - 1))) return nullptr;
        if (!Game::Read(map + ((off + size - 1) & (mapSize - 1)) * 8, top)) return nullptr;
        return reinterpret_cast<float*>(top);
    }
    // The same for the view or world stack of the hand pass (view at +0 of the block).
    constexpr int kViewStack = 0, kWorldStack = 0x40;
    float* StackTop(uintptr_t ctx, int stack, uint8_t*& dirty)
    {
        uintptr_t screen = 0, block = 0;
        if (!Game::Read(ctx + 0x28, screen) || !screen || !Game::Read(screen + 0x18, block) || !block) return nullptr;
        dirty = reinterpret_cast<uint8_t*>(block + stack + 0x38);
        return Top(block + stack);
    }

    // "Stretch hand" widens each hand where it is. Both are drawn by the same call: the main hand's place is used for all of it,
    // and the matrix the game pushes for the off hand alone is moved over to the off hand's place.
    struct Stretching
    {
        float k = 1.f, main = 0.f, off = 0.f;
        float view[16];
    };
    thread_local const Stretching* t_stretching = nullptr;
    const uint8_t* s_offhandReturn = nullptr;
    using PushFn = void*(__fastcall*)(void* stack, void* a, void* b, void* c); // MatrixStack::push, with or without a matrix
    PushFn oPush;
    void* __fastcall hkPush(void* stack, void* a, void* b, void* c)
    {
        const void* from = _ReturnAddress();
        void* result = oPush(stack, a, b, c);
        if (from == s_offhandReturn && t_stretching)
            if (float* top = Top(reinterpret_cast<uintptr_t>(stack)))
                HandStretch::Reanchor(top, t_stretching->view, t_stretching->k, t_stretching->main, t_stretching->off);
        return result;
    }
    // A map is held in both hands, in the middle of the screen: that is where it is widened from.
    bool HoldsMap()
    {
        char held[64] = "";
        return Game::HeldItem(held, sizeof held) && !strcmp(held, "filled_map");
    }

    using RenderFn = void(__fastcall*)(void*, void*, void*, uint8_t);
    RenderFn oRender;
    void __fastcall hkRender(void* self, void* ctx, void* r8, uint8_t flags)
    {
        uint8_t* dirty = nullptr;
        const bool styled = s_swing && s_swing->Styled();
        const float stretch = Camera::handStretch;
        float* top = (s_viewmodel && s_viewmodel->enabled) || styled || stretch != 1.f ? StackTop(reinterpret_cast<uintptr_t>(ctx), kWorldStack, dirty) : nullptr;
        float saved[16];
        if (top) memcpy(saved, top, sizeof saved);
        if (top && s_viewmodel && s_viewmodel->enabled) s_viewmodel->Apply(top);
        Stretching stretching;
        if (stretch != 1.f) // the hand has its own projection
        {
            uint8_t* viewDirty = nullptr;
            const float* view = top ? StackTop(reinterpret_cast<uintptr_t>(ctx), kViewStack, viewDirty) : nullptr;
            if (view)
            {
                memcpy(stretching.view, view, sizeof stretching.view);
                stretching.k = stretch;
                if (!HoldsMap())
                {
                    stretching.main = HandStretch::Slope(top, view, HandStretch::kGrip);
                    stretching.off = HandStretch::Slope(top, view, HandStretch::kOffGrip);
                }
                HandStretch::Widen(top, view, stretch, stretching.main);
                t_stretching = &stretching;
            }
            static bool logged = false;
            if (!logged) logged = true, Log("hand: widened x%.3f in place, matrices %s, grip at %.2f / %.2f", stretch, view ? "found" : "NOT found", stretching.main, stretching.off);
        }
        const uintptr_t player = Game::LocalPlayer();
        float anim = 0.f, prev = 0.f;
        const bool zeroed = styled && player && Game::Read(player + kAttackAnim, anim) && Game::Read(player + kAttackAnimPrev, prev);
        if (zeroed)
        {
            const float p = s_swing->Progress(anim);
            if (top && p > 0.f) s_swing->Apply(top, p);
            Game::Write(player + kAttackAnim, 0.f);
            Game::Write(player + kAttackAnimPrev, 0.f);
        }
        if (top) *dirty = 1;
        oRender(self, ctx, r8, flags);
        t_stretching = nullptr;
        if (zeroed)
        {
            Game::Write(player + kAttackAnim, anim);
            Game::Write(player + kAttackAnimPrev, prev);
        }
        if (top)
        {
            memcpy(top, saved, sizeof saved);
            *dirty = 1;
        }
    }

#if CLAWZ_SWING_HAND
    using DurationFn = int(__fastcall*)(void* mob, unsigned hand);
    DurationFn oDuration;
    int __fastcall hkDuration(void* mob, unsigned hand)
    {
        const int ticks = oDuration(mob, hand);
#else
    using DurationFn = int(__fastcall*)(void*);
    DurationFn oDuration;
    int __fastcall hkDuration(void* mob)
    {
        const int ticks = oDuration(mob);
#endif
        return s_swing && s_swing->enabled && mob == reinterpret_cast<void*>(Game::LocalPlayer()) ? s_swing->Duration(ticks) : ticks;
    }
}

Module* CreateViewmodel()
{
    s_viewmodel = new Viewmodel();
    s_viewmodel->available = Hook(Sigs::Resolve(Sigs::ItemInHandRender), &hkRender, reinterpret_cast<void**>(&oRender), "ItemInHandRenderer::render");
    if (uint8_t* call = Sigs::Resolve(Sigs::OffhandPush)) // call rel32
    {
        s_offhandReturn = call + 5;
        Hook(call + 5 + *reinterpret_cast<int32_t*>(call + 1), &hkPush, reinterpret_cast<void**>(&oPush), "MatrixStack::push");
    }
    return s_viewmodel;
}

Module* CreateSwing()
{
    s_swing = new Swing();
    s_swing->available = Hook(Sigs::Resolve(Sigs::MobSwingDuration), &hkDuration, reinterpret_cast<void**>(&oDuration), "Mob::getCurrentSwingDuration");
    return s_swing;
}

void SwingDebugHold() { if (s_swing) s_swing->forceUntil = ModuleUtil::Seconds() + 6.0; }
