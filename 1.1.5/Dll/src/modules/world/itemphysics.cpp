// Item Physics: ItemRenderer::render (vtable[5] @0x14056FCC0) + matrix rotate @0x140180010 at its two call sites.
#include "common.h"
#include <intrin.h>

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Item Physics
    // ItemRenderer::render(this, ItemEntity*, Vec3* pos, ?, float partial): translate(pos + bob), then
    // a camera-facing rotation for flat item sprites (call returning at render+0x65E) or a constant
    // spin for 3D block items (render+0x83A). Hooked: bob removed via the position argument, both
    // rotations replaced so items rest on the ground with a fixed random yaw (tumbling while airborne).
    class ItemPhysics : public Module
    {
    public:
        ItemPhysics() : Module("Item Physics", "Dropped items lie flat on the ground instead of spinning", Category::World)
        {
            settings.push_back(Setting::MakeToggle("Tumble while falling", true));
            settings.push_back(Setting::MakeSlider("Tumble speed", 1.f, 0.3f, 3.f, "%.1fx").Under(0));
        }
    };
    ItemPhysics* s_itemPhysics;

    using ItemRenderFn = void(__fastcall*)(void* self, uint8_t* entity, float* pos, void* a4, float partial);
    using RotateFn = void(__fastcall*)(float* matrix, float degrees, float x, float y, float z);
    ItemRenderFn oItemRender;
    RotateFn oRotate;
    void *s_spriteRotateReturn, *s_blockRotateReturn;
    thread_local uint8_t* t_item = nullptr;

    float ItemYaw(uint8_t* e) { return *reinterpret_cast<float*>(e + 0xEB4) * (180.f / kPi); } // per-item random hover offset
    // Tumble per item: spins while airborne, then settles onto its nearest flat side (instead of
    // snapping flat the moment it lands). `step` = rotation between flat poses (sprite 180, block 90).
    struct Tumble
    {
        float angle = 0.f;
        double updated = 0.0;
    };
    std::unordered_map<uint8_t*, Tumble> s_tumble;
    double s_tumbleSweep = 0.0;

    float ItemTumble(uint8_t* e, float step)
    {
        if (!s_itemPhysics->settings[0].on) return 0.f;
        const double now = Seconds();
        if (now - s_tumbleSweep > 1.0) // forget items no longer drawn (picked up, despawned)
        {
            s_tumbleSweep = now;
            std::erase_if(s_tumble, [&](const auto& kv) { return now - kv.second.updated > 2.0; });
        }
        auto [it, fresh] = s_tumble.try_emplace(e);
        Tumble& t = it->second;
        const float dt = fresh ? 0.f : static_cast<float>(std::clamp(now - t.updated, 0.0, 0.1));
        t.updated = now;
        if (!Game::OnGround(reinterpret_cast<uintptr_t>(e)))
            t.angle = std::fmod(t.angle + 300.f * s_itemPhysics->settings[1].value * dt, 360.f);
        else
        {
            const float rest = std::round(t.angle / step) * step;
            t.angle = rest + (t.angle - rest) * std::exp(-12.f * dt);
            if (std::fabs(t.angle - rest) < 0.05f) t.angle = rest;
        }
        return t.angle;
    }

    void __fastcall hkItemRender(void* self, uint8_t* entity, float* pos, void* a4, float partial)
    {
        if (!s_itemPhysics || !s_itemPhysics->enabled || !entity || !pos) return oItemRender(self, entity, pos, a4, partial);
        // Vanilla bob: (sin((age + a) / 10 + hover) + 1) * 0.1, skipped by the game when +0xEC0 is set.
        float bob = 0.f;
        if (!entity[0xEC0])
            bob = (std::sin((*reinterpret_cast<int*>(entity + 0xEA8) + partial) / 10.f + *reinterpret_cast<float*>(entity + 0xEB4)) + 1.f) * 0.1f;
        float p[3] = {pos[0], pos[1] - bob - 0.07f, pos[2]};
        t_item = entity;
        oItemRender(self, entity, p, a4, partial);
        t_item = nullptr;
    }

    void __fastcall hkRotate(float* matrix, float degrees, float x, float y, float z)
    {
        if (!t_item) return oRotate(matrix, degrees, x, y, z);
        void* from = _ReturnAddress();
        if (from == s_spriteRotateReturn)
        {
            // Flat sprite: lie on the ground, turned by the item's own random yaw.
            oRotate(matrix, ItemYaw(t_item), 0.f, 1.f, 0.f);
            oRotate(matrix, 90.f + ItemTumble(t_item, 180.f), 1.f, 0.f, 0.f);
            return;
        }
        if (from == s_blockRotateReturn)
        {
            oRotate(matrix, ItemYaw(t_item), 0.f, 1.f, 0.f);
            if (const float tumble = ItemTumble(t_item, 90.f)) oRotate(matrix, tumble, 1.f, 0.f, 0.f);
            return;
        }
        oRotate(matrix, degrees, x, y, z);
    }
}

Module* CreateItemPhysics()
{
    s_itemPhysics = new ItemPhysics();
    void** itemRenderer = Game::FindVTable(".?AVItemRenderer@@");
    uint8_t* rotate = Modules::FindPattern("48 8B C4 53 48 81 EC 80 00 00 00 F3 0F 10 84 24 B0 00 00 00 4C 8D 48 98 48 8B D9");
    if (itemRenderer && rotate)
    {
        auto* render = static_cast<uint8_t*>(itemRenderer[5]);
        // Both sites must be `call rotate` (E8 rel32) right before the return addresses.
        auto callsRotate = [&](uint8_t* ret) { return ret[-5] == 0xE8 && ret + *reinterpret_cast<int32_t*>(ret - 4) == rotate; };
        uint8_t *sprite = render + 0x65E, *block = render + 0x83A;
        if (callsRotate(sprite) && callsRotate(block))
        {
            s_spriteRotateReturn = sprite;
            s_blockRotateReturn = block;
            s_itemPhysics->available = Hook(render, &hkItemRender, reinterpret_cast<void**>(&oItemRender), "ItemRenderer::render") &&
                                       Hook(rotate, &hkRotate, reinterpret_cast<void**>(&oRotate), "matrix rotate");
        }
        else s_itemPhysics->available = false, Log("itemphysics: item renderer rotate sites not recognized");
    }
    else s_itemPhysics->available = false;
    return s_itemPhysics;
}
