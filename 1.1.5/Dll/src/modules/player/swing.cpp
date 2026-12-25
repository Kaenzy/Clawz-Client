// Swing: replaces the held-item swing motion (getAttackAnim hook at the item render call site).
#include "common.h"
#include <intrin.h>

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Swing
    // ItemInHandRenderer::render (@0x1405A11F0) is Java's renderItemInFirstPerson: f = getAttackAnim(a)
    // (Mob vtable+0x6B0 @0x140A203F0), translate(-0.4 sin(sqrt(f) pi), 0.2 sin(2 sqrt(f) pi), -0.2 sin(f pi)),
    // translate(0.56, -0.52 - 0.6 equip, -0.72), rotY 45, rotY -20 sin(f^2 pi), rotZ/rotX -20/-80 sin(sqrt(f) pi),
    // scale 0.4. Returning 0 at the held-item call site removes the vanilla swing; the style's motion is
    // multiplied into the matrix the render just pushed, moved into the item frame (pivot, after rotY 45).
    class Swing : public Module
    {
    public:
        Swing() : Module("Swing", "Custom held-item swing animations", Category::Player)
        {
            settings.push_back(Setting::MakeChoice("Style", 0, {"Flux", "Exhibition", "Slide", "Push", "Spin"}));
            settings.push_back(Setting::MakeSlider("Strength", 1.f, 0.25f, 2.f, "%.2fx"));
            settings.push_back(Setting::MakeSlider("Swing speed", 1.f, 0.25f, 3.f, "%.2fx"));
        }

        // Swing progress at the chosen speed, on our own clock. The game's f runs 0..1 over 6 ticks (0.3 s)
        // and, while you hold to mine / attack, restarts every few ticks before finishing: a restart while
        // our swing still plays is queued and the next swing follows on seamlessly (no snapping back) if
        // the game is still swinging when ours ends.
        float Progress(float f)
        {
            const double now = Seconds(), duration = 0.3 / settings[2].value;
            const bool restarted = f > 0.f && (m_lastF <= 0.f || f < m_lastF - 0.05f);
            m_lastF = f;
            if (restarted)
            {
                if (m_start < 0.0) m_start = now - f * duration; // idle: start in step with the game
                else m_queued = true;
            }
            if (m_start < 0.0) return 0.f;
            float t = float((now - m_start) / duration);
            if (t >= 1.f)
            {
                // Keep going only if you're still swinging (the game's swing is running); a restart from
                // before you let go would otherwise play one extra swing.
                if (!m_queued || f <= 0.f) { m_start = -1.0, m_queued = false; return 0.f; }
                m_queued = false;
                m_start += duration * std::floor(t);
                t -= std::floor(t);
            }
            return std::max(t, 1e-4f);
        }

        // The style's motion at swing progress f (0..1), in the held item's frame (after rotY 45).
        void Motion(float f, float* r) const
        {
            const float k = settings[1].value, pi = 3.14159265f;
            const float s = std::sin(std::sqrt(f) * pi), s2 = std::sin(f * f * pi);
            float t[16];
            Translation4(0, 0, 0, r);
            auto rot = [&](float deg, float x, float y, float z) { Rotation4(deg, x, y, z, t); Mul4(r, t, r); };
            auto move = [&](float x, float y, float z) { Translation4(x * k, y * k, z * k, t); Mul4(r, t, r); };
            switch (settings[0].choice)
            {
            case 0: // Flux: smooth diagonal chop
                rot(-s * 25.f * k, s * 0.5f, 1.f, 4.f);
                rot(-s * 50.f * k, 1.f, s / 3.f, 0.f);
                break;
            case 1: // Exhibition: deeper, tilted chop
                rot(-s * 27.5f * k, s * 0.5f, 0.f, 4.f);
                rot(-s * 45.f * k, 1.f, s * 0.5f, 0.f);
                break;
            case 2: // Slide: straight downward swipe
                move(0.f, -0.05f * s, 0.f);
                rot(-s2 * 10.f * k, 0.f, 1.f, 0.f);
                rot(-s * 55.f * k, 1.f, 0.f, 0.f);
                break;
            case 3: // Push: thrust forward
                move(0.f, 0.05f * s, -0.25f * s);
                rot(-s * 20.f * k, 1.f, 0.f, 0.f);
                break;
            default: // Spin: one full flip per swing
                rot(-f * 360.f, 1.f, 0.f, 0.f);
                break;
            }
        }

    private:
        double m_start = -1.0;
        float m_lastF = 0.f;
        bool m_queued = false;

    public:
        void Apply(float* m, float f) const
        {
            float r[16], t[16];
            Motion(f, r);
            // M = M * T(p) * rotY(45) * r * rotY(-45) * T(-p), p = held-item spot.
            float x[16];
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
    };
    Swing* s_swing;
    void* s_itemSwingReturn; // return address of the held-item getAttackAnim call in ItemInHandRenderer::render
    uint8_t* s_matrixStack;  // world matrix stack (0x14192AED0): +8 end pointer (top = end - 0x40), +0x18 dirty

    using AttackAnimFn = float(__fastcall*)(void* mob, float partialTick);
    AttackAnimFn oAttackAnim;
    float __fastcall hkAttackAnim(void* mob, float partialTick)
    {
        const float f = oAttackAnim(mob, partialTick);
        if (!s_swing || !s_swing->enabled || _ReturnAddress() != s_itemSwingReturn) return f;
        const float p = s_swing->Progress(f);
        if (p > 0.f)
        {
            s_swing->Apply(reinterpret_cast<float*>(*reinterpret_cast<uint8_t**>(s_matrixStack + 8) - 0x40), p);
            s_matrixStack[0x18] = 1;
        }
        return 0.f;
    }
}

Module* CreateSwing()
{
    s_swing = new Swing();
    if (uint8_t* site = Modules::FindPattern("49 8B 06 41 0F 28 CA 49 8B CE FF 90 B0 06 00 00 0F 57 F6 F3 0F 51 F0"))
        s_itemSwingReturn = site + 16; // after the 6-byte call at +10
    if (uint8_t* lea = Modules::FindPattern("44 0F 28 D2 88 54 24 44 48 8B F1 48 8D 54 24 48 48 8D 0D"))
        s_matrixStack = lea + 23 + *reinterpret_cast<int32_t*>(lea + 19);
    uint8_t* attackAnim = Modules::FindPattern("F3 0F 10 99 F8 11 00 00 0F 57 D2 F3 0F 10 81 FC 11 00 00");
    Log("swing: site %p, matrix stack %p", s_itemSwingReturn, s_matrixStack);
    s_swing->available = s_itemSwingReturn && s_matrixStack &&
                         Hook(attackAnim, &hkAttackAnim, reinterpret_cast<void**>(&oAttackAnim), "Mob::getAttackAnim");
    return s_swing;
}
