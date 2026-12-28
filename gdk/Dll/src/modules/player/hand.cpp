// Viewmodel and Swing (first-person hand, 1.26).
// - The hand pass (0x4c4400) pushes the world matrix, bobs / sways it, then calls ItemInHandRenderer::render
//   (this, BaseActorRenderContext* ctx, r8, flags) which draws the arm and the held item. Hooked: the top of
//   the world matrix stack is multiplied by the viewmodel transform for the call and put back afterwards.
//   ctx +0x28 = ScreenContext, +0x18 -> MatrixPtr block, world stack at +0x40 = MSVC deque<mat4> (one
//   matrix per block): map +0x48, map size +0x50, offset +0x58, size +0x60, dirty byte +0x78.
// - While an item is used the game's packs also show the left arm (player.render_controllers.json: leftArm if
//   !query.item_is_charged && 0 < variable.item_use_normalized < 1). It is meant for loading a crossbow, the only item with
//   a pose for it; with food or a bow it is just outside the picture, until the hand is moved. While we move it,
//   query.item_is_charged says yes for these items: that hides the arm, nothing else reads it for them. The same for the arm that
//   holds a map in the left hand when the two hands are moved differently: the arm is drawn with the right hand, the map isn't.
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
        Viewmodel() : Module("Viewmodel", "Move, rotate and scale each hand and its item", Category::Player)
        {
            settings.push_back(Setting::MakeToggle("Lock both hands", false).Descs({"Each hand has its own settings", "The left hand mirrors the right one"}));
            // The right hand's names are the ones from before the left hand had its own: saved settings stay.
            static const char* kNames[2][7] = {
                {"Position X", "Position Y", "Position Z", "Rotation X", "Rotation Y", "Rotation Z", "Scale"},
                {"Left position X", "Left position Y", "Left position Z", "Left rotation X", "Left rotation Y", "Left rotation Z", "Left scale"}};
            for (int hand = 0; hand < 2; ++hand)
                for (int i = 0; i < 7; ++i)
                    settings.push_back((i < 3   ? Setting::MakeSlider(kNames[hand][i], 0.f, -1.5f, 1.5f, "%.2f")
                                        : i < 6 ? Setting::MakeSlider(kNames[hand][i], 0.f, -180.f, 180.f, "%.0f°")
                                                : Setting::MakeSlider(kNames[hand][i], 1.f, 0.3f, 2.f, "%.2fx"))
                                           .In(hand ? "LEFT HAND" : "RIGHT HAND", kNames[0][i]));
        }
        enum { kLock, kRight, kLeft = kRight + 7 };
        bool SettingVisible(int i) const override { return i < kLeft || !settings[kLock].on; }

        struct Pose { float v[7]; }; // position, rotation in degrees, scale
        Pose Right() const { return Read(kRight); }
        // Locked: the right hand's mirror image, so both go outwards, up, forwards... together.
        Pose Left() const
        {
            if (!settings[kLock].on) return Read(kLeft);
            Pose p = Read(kRight);
            for (int i : {0, 4, 5}) p.v[i] = -p.v[i];
            return p;
        }
        // Whether the left arm, which the game draws with the right hand, would be in the wrong place.
        bool Apart() const
        {
            const Pose a = Right(), b = Left();
            return memcmp(a.v, b.v, sizeof a.v) != 0;
        }

        // M = M * T * pivot * Ry * Rx * Rz * S * pivot^-1 (camera space: x right, y up, -z forward; rotation
        // and scale around the held item's usual spot, not the camera).
        static void Apply(float* m, const Pose& pose, const float* pivot)
        {
            constexpr float kDeg = 3.14159265f / 180.f;
            const float x = pose.v[3] * kDeg, y = pose.v[4] * kDeg, z = pose.v[5] * kDeg, s = pose.v[6];
            const float cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y), cz = std::cos(z), sz = std::sin(z);
            const float t[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, pose.v[0], pose.v[1], pose.v[2], 1};
            const float ry[16] = {cy, 0, -sy, 0, 0, 1, 0, 0, sy, 0, cy, 0, 0, 0, 0, 1};
            const float rx[16] = {1, 0, 0, 0, 0, cx, sx, 0, 0, -sx, cx, 0, 0, 0, 0, 1};
            const float rz[16] = {cz, sz, 0, 0, -sz, cz, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            const float sc[16] = {s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, 0, 0, 0, 1};
            const float toPivot[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, pivot[0], pivot[1], pivot[2], 1};
            const float fromPivot[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -pivot[0], -pivot[1], -pivot[2], 1};
            float a[16];
            Mul4(t, toPivot, a);
            Mul4(a, ry, a);
            Mul4(a, rx, a);
            Mul4(a, rz, a);
            Mul4(a, sc, a);
            Mul4(a, fromPivot, a);
            Mul4(m, a, m);
        }

    private:
        Pose Read(int first) const
        {
            Pose p;
            for (int i = 0; i < 7; ++i) p.v[i] = settings[first + i].value;
            return p;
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

    // The game draws both hands in one call, on one world matrix. That one is made the right hand's; what belongs to the left hand
    // is moved from there to where the left hand should be (its own Viewmodel, its own place for "Stretch hand", no Swing):
    // - items: the world matrix is pushed for them alone (hkPush),
    // - attachables (shield, trident, crossbow...): drawn with the player's model, one call per slot (hkAttachable).
    thread_local const float* t_toLeft = nullptr;
    void MoveToLeft(float* top, uint8_t* dirty)
    {
        Mul4(t_toLeft, top, top);
        *dirty = 1;
    }
    const uint8_t* s_offhandReturn = nullptr;
    using PushFn = void*(__fastcall*)(void* stack, void* a, void* b, void* c); // MatrixStack::push, with or without a matrix
    PushFn oPush;
    void* __fastcall hkPush(void* stack, void* a, void* b, void* c)
    {
        const void* from = _ReturnAddress();
        void* result = oPush(stack, a, b, c);
        if (from == s_offhandReturn && t_toLeft)
            if (float* top = Top(reinterpret_cast<uintptr_t>(stack))) MoveToLeft(top, static_cast<uint8_t*>(stack) + 0x38);
        return result;
    }
    using AttachableFn = void(__fastcall*)(void* self, void* item, const int* slot, const uintptr_t* params, void* actor);
    AttachableFn oAttachable;
    void __fastcall hkAttachable(void* self, void* item, const int* slot, const uintptr_t* params, void* actor)
    {
        constexpr int kOffHandSlot = 6;
        uint8_t* dirty = nullptr;
        float* top = t_toLeft && *slot == kOffHandSlot ? StackTop(params[0], kWorldStack, dirty) : nullptr;
        if (!top) return oAttachable(self, item, slot, params, actor);
        float saved[16];
        memcpy(saved, top, sizeof saved);
        MoveToLeft(top, dirty);
        oAttachable(self, item, slot, params, actor);
        memcpy(top, saved, sizeof saved);
        *dirty = 1;
    }
    // A map is held in both hands, in the middle of the screen: that is where it is widened from.
    bool HoldsMap()
    {
        char held[64] = "";
        return Game::HeldItem(held, sizeof held) && !strcmp(held, "filled_map");
    }

    // Ticks of use left (Player vtable slot, ItemInUseComponent::mDuration).
    int UseRemaining(uintptr_t player)
    {
        __try { return reinterpret_cast<int(__fastcall*)(uintptr_t)>((*reinterpret_cast<void***>(player))[Off::kItemUseDuration])(player); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }
    bool HoldsCrossbow()
    {
        char held[64] = "";
        return Game::HeldItem(held, sizeof held) && strstr(held, "crossbow");
    }
    bool LoadsCrossbow(uintptr_t player) { return player && UseRemaining(player) > 0 && HoldsCrossbow(); }
    bool UsesOtherThanCrossbow(uintptr_t player) { return player && UseRemaining(player) > 0 && !HoldsCrossbow(); }

    thread_local uintptr_t t_hideLeftArm = 0; // the player whose hand is being drawn
    using ChargedFn = const void*(__fastcall*)(void* self, uintptr_t params, const uintptr_t* args);
    ChargedFn oCharged;
    const void* __fastcall hkCharged(void* self, uintptr_t params, const uintptr_t* args)
    {
        alignas(16) static const struct { int type = 0, pad = 0; float value = 1.f; char rest[0x100] = {}; } yes; // a number, laid out as the game's own
        if (t_hideLeftArm && args[0] == args[1] && *reinterpret_cast<const uintptr_t*>(params + 0x38) == t_hideLeftArm)
        {
            static bool logged = false;
            if (!logged) logged = true, Log("hand: left arm hidden");
            return &yes;
        }
        return oCharged(self, params, args);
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
        const bool moved = top && s_viewmodel && s_viewmodel->enabled;
        float left[16], toLeft[16];
        if (top) memcpy(left, saved, sizeof left);
        if (moved)
        {
            Viewmodel::Apply(top, s_viewmodel->Right(), HandStretch::kGrip);
            Viewmodel::Apply(left, s_viewmodel->Left(), HandStretch::kOffGrip);
        }
        if (stretch != 1.f) // the hand has its own projection
        {
            uint8_t* viewDirty = nullptr;
            const float* view = top ? StackTop(reinterpret_cast<uintptr_t>(ctx), kViewStack, viewDirty) : nullptr;
            float slope = 0.f, leftSlope = 0.f;
            if (view)
            {
                if (!HoldsMap()) slope = HandStretch::Slope(top, view, HandStretch::kGrip), leftSlope = HandStretch::Slope(left, view, HandStretch::kOffGrip);
                HandStretch::Widen(top, view, stretch, slope);
                HandStretch::Widen(left, view, stretch, leftSlope);
            }
            static bool logged = false;
            if (!logged) logged = true, Log("hand: widened x%.3f in place, matrices %s, grip at %.2f / %.2f", stretch, view ? "found" : "NOT found", slope, leftSlope);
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
        if (top && HandStretch::Between(top, left, toLeft)) t_toLeft = toLeft;
        t_hideLeftArm = top && (moved && s_viewmodel->Apart() ? !LoadsCrossbow(player) : UsesOtherThanCrossbow(player)) ? player : 0;
        oRender(self, ctx, r8, flags);
        t_hideLeftArm = 0;
        t_toLeft = nullptr;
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
    Hook(Sigs::Resolve(Sigs::RenderAttachable), &hkAttachable, reinterpret_cast<void**>(&oAttachable), "DataDrivenModel::renderAttachableNoChecks");
    Hook(Sigs::Resolve(Sigs::ItemIsCharged), &hkCharged, reinterpret_cast<void**>(&oCharged), "query.item_is_charged");
    return s_viewmodel;
}

Module* CreateSwing()
{
    s_swing = new Swing();
    s_swing->available = Hook(Sigs::Resolve(Sigs::MobSwingDuration), &hkDuration, reinterpret_cast<void**>(&oDuration), "Mob::getCurrentSwingDuration");
    return s_swing;
}

void SwingDebugHold() { if (s_swing) s_swing->forceUntil = ModuleUtil::Seconds() + 6.0; }
