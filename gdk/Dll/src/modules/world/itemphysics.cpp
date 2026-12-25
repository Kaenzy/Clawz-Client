// Item Physics: dropped items tumble (on two axes) while they fly and come to rest lying flat at a random angle,
// instead of bobbing and spinning (like the Java PvP clients' item physics).
// ItemInHandRenderer::renderItem (this, BaseActorRenderContext*, Actor*, ItemStack*, 4 bools) draws one item
// model; for a dropped item (ActorTypeComponent 0x40, caller = the item actor renderer) the top of the world
// matrix stack (ctx +0x28 = ScreenContext, see hand.cpp) already holds position + bob + spin + scale. It is
// replaced for the call by: position (RenderPositionComponent = the item box centre, drawn position of this
// frame) x yaw x tumble X x tumble Z x the game's scale. Model origins: a sprite's bottom centre (16 px = 1 unit; centred
// with -0.5 on Y), a block cube's centre. Block items (ItemStack Block* +0x18) rest on a face, sprites flat.
// Landed = the game's on-ground flag, feet on a block / slab surface while barely moving vertically, or the
// drawn height unchanged for 0.08 s (the flag alone arrives late, which kept items tumbling after they landed). Stacks render several copies; they all land on one spot.
#include "common.h"
#include "sigs.h"
#include "world.h"
#include "ecs.h"
#include <mutex>
#include <unordered_map>

namespace
{
    using namespace ModuleUtil;

    constexpr int kActorItem = 0x40;

    class ItemPhysics : public Module
    {
    public:
        ItemPhysics() : Module("Item Physics", "Dropped items tumble through the air and land flat instead of floating", Category::World)
        {
            settings.push_back(Setting::MakeToggle("Tumble in the air", true));
            settings.push_back(Setting::MakeSlider("Tumble speed", 1.f, 0.25f, 3.f, "%.2fx").Under(0));
        }

        void OnDisable() override
        {
            std::lock_guard lock(m_mutex);
            m_items.clear();
        }

        struct Pose
        {
            float yaw, tumbleX, tumbleZ; // degrees: around the vertical axis, end over end, sideways
        };

        // Render thread, once per drawn copy: the item's pose now. `flat` = sprite (rests every 180 degrees),
        // else a block (every 90).
        Pose Update(uintptr_t actor, float feetY, float velY, bool groundFlag, bool flat)
        {
            std::lock_guard lock(m_mutex);
            const double now = Seconds();
            auto [it, added] = m_items.try_emplace(actor);
            Item& item = it->second;
            if (added)
            {
                uint64_t h = actor * 0x9E3779B97F4A7C15ull;
                h ^= h >> 29;
                item.yaw = static_cast<float>(h % 360);
                // Each item tumbles on its own: both axes, different rates and directions.
                item.rateX = (0.75f + static_cast<float>((h >> 12) % 100) / 400.f) * ((h >> 9) & 1 ? 1.f : -1.f);
                item.rateZ = (0.35f + static_cast<float>((h >> 20) % 100) / 300.f) * ((h >> 10) & 1 ? 1.f : -1.f);
                item.y = feetY;
                item.still = now;
            }
            const float dt = item.seen > 0.0 ? static_cast<float>(std::clamp(now - item.seen, 0.0, 0.1)) : 0.f;
            item.seen = now;
            if (std::fabs(feetY - item.y) > 0.002f) item.y = feetY, item.still = now;
            // Landed: the game's flag (arrives a few ticks late), the drawn height standing still, or resting
            // on a block / slab surface (feet on a whole or half block) without moving up or down fast.
            const float frac = feetY - std::floor(feetY);
            const bool onSurface = (frac < 0.02f || frac > 0.98f || std::fabs(frac - 0.5f) < 0.02f) && std::fabs(velY) < 0.08f;
            const bool landed = groundFlag || onSurface || now - item.still > 0.08;

            if (!landed && settings[0].on)
            {
                const float spin = dt * 540.f * settings[1].value;
                item.tumbleX = std::fmod(item.tumbleX + item.rateX * spin + 360.f, 360.f);
                item.tumbleZ = std::fmod(item.tumbleZ + item.rateZ * spin + 360.f, 360.f);
            }
            else
            {
                // Settle onto the nearest resting angle (quick ease, so a landing doesn't snap).
                const float step = flat ? 180.f : 90.f, k = 1.f - std::exp(-22.f * dt);
                for (float* a : {&item.tumbleX, &item.tumbleZ})
                {
                    const float rest = std::round(*a / step) * step;
                    *a += (rest - *a) * k;
                    if (std::fabs(rest - *a) < 0.05f) *a = std::fmod(rest + 360.f, 360.f);
                }
            }
            if (now - m_swept > 5.0) // forget items not drawn for a while (picked up, despawned, out of view)
            {
                m_swept = now;
                std::erase_if(m_items, [&](const auto& kv) { return now - kv.second.seen > 5.0; });
            }
            return {item.yaw, item.tumbleX, item.tumbleZ};
        }

    private:
        struct Item
        {
            float yaw = 0.f, rateX = 1.f, rateZ = 0.5f, tumbleX = 0.f, tumbleZ = 0.f, y = 0.f;
            double seen = 0.0, still = 0.0;
        };
        std::mutex m_mutex;
        std::unordered_map<uintptr_t, Item> m_items;
        double m_swept = 0.0;
    };
    ItemPhysics* s_module;

    // The top matrix of the world stack (as hand.cpp), nullptr when unreadable.
    float* WorldTop(uintptr_t ctx, uint8_t*& dirty)
    {
        uintptr_t screen = 0, block = 0, map = 0, mapSize = 0, off = 0, size = 0, top = 0;
        if (!Game::Read(ctx + 0x28, screen) || !screen || !Game::Read(screen + 0x18, block) || !block) return nullptr;
        if (!Game::Read(block + 0x48, map) || !Game::Read(block + 0x50, mapSize) || !Game::Read(block + 0x58, off) || !Game::Read(block + 0x60, size))
            return nullptr;
        if (!map || !size || !mapSize || (mapSize & (mapSize - 1))) return nullptr;
        if (!Game::Read(map + ((off + size - 1) & (mapSize - 1)) * 8, top) || !top) return nullptr;
        dirty = reinterpret_cast<uint8_t*>(block + 0x78);
        return reinterpret_cast<float*>(top);
    }

    // The item's matrix: position x yaw x tumble (around the model's centre) x scale.
    bool Build(uintptr_t actor, uintptr_t stack, float scale, float* out)
    {
        World::Vec3 p{}, mn{}, mx{};
        if (const auto* rp = Game::TryGet<Game::RenderPositionComponent>(actor)) p = {rp->pos[0], rp->pos[1] - 0.125f, rp->pos[2]};
        else if (World::ActorBox(actor, mn, mx)) p = {(mn.x + mx.x) * 0.5f, mn.y, (mn.z + mx.z) * 0.5f};
        else return false;
        const World::Vec3 o = World::Origin();
        uintptr_t block = 0;
        Game::Read(stack + 0x18, block);
        const bool flat = !block;
        uintptr_t sv = 0;
        float velY = 0.f;
        if (Game::Read(actor + Off::kStateVector, sv) && sv) Game::Read(sv + 0x1C, velY); // StateVectorComponent delta y
        const ItemPhysics::Pose pose = s_module->Update(actor, p.y, velY, World::OnGround(actor), flat);

        // Lift the model's centre off the ground: half a sprite's thickness (1/16) or half a cube.
        const float lift = flat ? scale / 32.f + 0.002f : scale * 0.5f + 0.002f;
        float m[16], r[16];
        Translation4(p.x - o.x, p.y - o.y + lift, p.z - o.z, m);
        Rotation4(pose.yaw, 0.f, 1.f, 0.f, r);
        Mul4(m, r, m);
        Rotation4(pose.tumbleX, 1.f, 0.f, 0.f, r);
        Mul4(m, r, m);
        Rotation4(pose.tumbleZ, 0.f, 0.f, 1.f, r);
        Mul4(m, r, m);
        if (flat)
        {
            Rotation4(90.f, 1.f, 0.f, 0.f, r);
            Mul4(m, r, m);
        }
        Translation4(0.f, 0.f, 0.f, r);
        r[0] = r[5] = r[10] = scale;
        Mul4(m, r, m);
        if (flat)
        {
            Translation4(0.f, -0.5f, 0.f, r);
            Mul4(m, r, m);
        }
        memcpy(out, m, sizeof m);
        return true;
    }

    using RenderItemFn = void*(__fastcall*)(void*, void*, void*, void*, uint64_t, uint64_t, uint64_t, uint64_t);
    RenderItemFn oRenderItem;
    void* __fastcall hkRenderItem(void* self, void* ctx, void* actor, void* stack, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8)
    {
        const auto* type = s_module && s_module->enabled && actor && stack ? Game::TryGet<Game::ActorTypeComponent>(reinterpret_cast<uintptr_t>(actor)) : nullptr;
        uint8_t* dirty = nullptr;
        float* top = type && type->type == kActorItem ? WorldTop(reinterpret_cast<uintptr_t>(ctx), dirty) : nullptr;
        if (!top) return oRenderItem(self, ctx, actor, stack, a5, a6, a7, a8);
        float saved[16];
        memcpy(saved, top, sizeof saved);
        const float scale = std::sqrt(top[0] * top[0] + top[1] * top[1] + top[2] * top[2]);
        if (!Build(reinterpret_cast<uintptr_t>(actor), reinterpret_cast<uintptr_t>(stack), scale, top)) return oRenderItem(self, ctx, actor, stack, a5, a6, a7, a8);
        *dirty = 1;
        void* result = oRenderItem(self, ctx, actor, stack, a5, a6, a7, a8);
        memcpy(top, saved, sizeof saved);
        *dirty = 1;
        return result;
    }
}

Module* CreateItemPhysics()
{
    s_module = new ItemPhysics();
    s_module->available = Hook(Sigs::Resolve(Sigs::ItemInHandRenderItem), &hkRenderItem, reinterpret_cast<void**>(&oRenderItem), "ItemInHandRenderer::renderItem");
    return s_module;
}
