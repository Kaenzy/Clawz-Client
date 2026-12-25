// No Hurt Cam: the view doesn't tilt when you take damage. 26.51 tilts it in two places (names from the
// game's PDB), so both are handled:
// - The world camera asks VanillaCameraAPI::tryGetDamageBobParameters(this, optional<DamageBobParameters>*
//   out, WeakRef<EntityContext>, float partial) every frame. DamageBobParameters: frames since death +0,
//   hit direction +4, hurt countdown +8, strength +0xC; the optional's has-value byte is at +0x10. The
//   countdown is set to 0, exactly what the game returns when you haven't been hit.
// - The first-person pass calls LevelRendererPlayer::bobHurt(this, Matrix&, float partial), which tilts the
//   hand's matrix. With no hit pending it leaves the matrix alone, so while alive the call is skipped.
// The fall-over when you die is kept in both.
#include "common.h"
#include "sigs.h"

namespace
{
    using namespace ModuleUtil;

    std::atomic<bool> s_on = false;

    struct DamageBob
    {
        float sinceDeath, hitYaw, hurtLeft, strength;
        bool hasValue;
    };
    using DamageBobFn = DamageBob*(__fastcall*)(void* self, DamageBob* out, void* entity, float partial);
    DamageBobFn oDamageBob;
    DamageBob* __fastcall hkDamageBob(void* self, DamageBob* out, void* entity, float partial)
    {
        DamageBob* r = oDamageBob(self, out, entity, partial);
        if (s_on && r && r->hasValue) r->hurtLeft = 0.f;
        return r;
    }

    using BobHurtFn = void(__fastcall*)(void* self, void* matrix, float partial);
    BobHurtFn oBobHurt;
    void __fastcall hkBobHurt(void* self, void* matrix, float partial)
    {
        float hp = 0.f, maxHp = 0.f;
        if (s_on && Game::Health(Game::LocalPlayer(), hp, maxHp) && hp > 0.f) return;
        oBobHurt(self, matrix, partial);
    }

    class NoHurtCam : public Module
    {
    public:
        NoHurtCam() : Module("No Hurt Cam", "The camera doesn't shake when you take damage", Category::Player) {}
        void OnEnable() override { s_on = true; }
        void OnDisable() override { s_on = false; }
    };
}

Module* CreateNoHurtCam()
{
    auto* m = new NoHurtCam();
    const bool camera = Hook(Sigs::Resolve(Sigs::DamageBobParameters), &hkDamageBob, reinterpret_cast<void**>(&oDamageBob),
                             "VanillaCameraAPI::tryGetDamageBobParameters");
    const bool hand = Hook(Sigs::Resolve(Sigs::BobHurt), &hkBobHurt, reinterpret_cast<void**>(&oBobHurt), "LevelRendererPlayer::bobHurt");
    m->available = camera && hand;
    return m;
}
