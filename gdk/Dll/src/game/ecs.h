#pragma once
// Entity components of 1.26 actors. The game keeps actor data in an EnTT registry (deps\entt, pinned to
// the commit the game uses so the registry / storage layouts match): Actor +0x8 = EntityContext
// {EntityRegistry&, entt::basic_registry<EntityId>&, EntityId}. Components are looked up by the hash the
// game registered them under (type_hash).
#include "offsets.h"
#include <entt/entt.hpp>
#include <cstdint>

struct EntityId
{
    uint32_t rawId;
    [[nodiscard]] constexpr bool operator==(const EntityId& other) const = default;
    [[nodiscard]] constexpr operator uint32_t() const { return rawId; }
};

struct EntityIdTraits
{
    using value_type = EntityId;
    using entity_type = uint32_t;
    using version_type = uint16_t;
    static constexpr entity_type entity_mask = 0x3FFFF; // lower 18 bits
    static constexpr entity_type version_mask = 0x3FFF; // upper 14 bits
};

// Every game component derives from this (empty) tag.
struct IEntityComponent {};

template <>
struct entt::entt_traits<EntityId> : entt::basic_entt_traits<EntityIdTraits>
{
    static constexpr std::size_t page_size = 2048;
};

template <std::derived_from<IEntityComponent> Type>
struct entt::component_traits<Type, EntityId>
{
    using element_type = Type;
    using entity_type = EntityId;
    static constexpr bool in_place_delete = true;
    static constexpr std::size_t page_size = 128 * !std::is_empty_v<Type>;
};

template <typename Type>
struct entt::storage_type<Type, EntityId>
{
    using type = basic_storage<Type, EntityId>;
};

template <std::derived_from<IEntityComponent> Type>
struct entt::type_hash<Type>
{
    [[nodiscard]] static consteval id_type value() noexcept { return Type::type_hash; }
    [[nodiscard]] consteval operator id_type() const noexcept { return value(); }
};

namespace Game
{
    bool Read(const void* src, void* dst, size_t size); // game.h

    struct Vec2f { float x, y; };

    // Movement keys as the input system sees them (bit fields, 16 bytes).
    struct MoveInputState
    {
        bool sneakDown : 1, sneakToggleDown : 1, wantDownSlow : 1, wantUpSlow : 1, blockSelectDown : 1, ascendBlock : 1, descendBlock : 1, jumpDown : 1;
        bool sprintDown : 1, upLeft : 1, upRight : 1, downLeft : 1, downRight : 1, up : 1, down : 1, left : 1;
        bool right : 1, ascend : 1, descend : 1, changeHeight : 1, lookCenter : 1, sneakInputCurrentlyDown : 1, sneakInputWasReleased : 1,
            sneakInputWasPressed : 1;
        bool jumpInputWasReleased : 1, jumpInputWasPressed : 1, jumpInputCurrentlyDown : 1;
        Vec2f analogMoveVector;
        uint8_t lookSlightDir, lookNormalDir, lookSmoothDir;
    };
    static_assert(sizeof(MoveInputState) == 16);

    struct MoveInputComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x018B1887;
        MoveInputState inputState;
        MoveInputState rawInputState; // keys held this tick (before the game's own sneak/sprint logic)
        int8_t holdAutoJumpInWaterTicks;
        Vec2f move, lookDelta, interactDir;
        float displacement[3], displacementDelta[3], cameraOrientation[3];
        bool sneaking : 1, sprinting : 1, wantUp : 1, wantDown : 1, jumping : 1, autoJumpingInWater : 1, moveInputStateLocked : 1, persistSneak : 1;
        bool autoJumpEnabled : 1, isCameraRelativeMovementEnabled : 1, isRotControlledByMoveDirection : 1;
        bool isPaddling[2];
    };

    // Where the actor is drawn this frame (interpolated / client-lerped position; the item renderer's base).
    struct RenderPositionComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0xE53C7221;
        float pos[3];
    };

    // Actor type id (ActorType enum): 0x13F player, 0x40 dropped item; bit 0x100 = a Mob (living).
    struct ActorTypeComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x4F6BA419;
        int type;
    };
    // 0 survival, 1 creative, 2 adventure, 5 = the world's default, 6 spectator
    struct ActorGameTypeComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x88D3EDDF;
        int type;
    };
    // The entity's id for the server, the one in the player list.
    struct ActorUniqueIDComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x18F957AF;
        int64_t id;
    };
    // The entity's number in this session: what packets about it carry.
    struct RuntimeIDComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0xFC0DBBB5;
        uint64_t id;
    };
    // Who a player is for the server. Its size and the UUID's place are the same in all three versions.
    struct UserEntityIdentifierComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x0B845379;
        uint8_t other[0xB8];
        uint64_t uuid[2];
        uint8_t rest[0x250 - 0xC8];
    };
    static_assert(sizeof(UserEntityIdentifierComponent) == 0x250);
    constexpr int kActorPlayer = 0x13F, kActorMobBit = 0x100;

    // Actor flags (std::bitset<130>): bit 1 sneaking, 5 invisible, 16 immobile (no AI).
    struct ActorDataFlagComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0xC67426F3;
        uint64_t bits[3];
        bool Has(int i) const { return (bits[i / 64] >> (i % 64)) & 1; }
    };

    // Tag: the actor stands on the ground (empty component; present or not).
    struct OnGroundFlagComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0xC29078A0;
    };
    // Attributes: parallel vectors ids (u32) / instances (0x80 each); read through Game::Health.
    struct AttributesComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0xFD3B0613;
        uintptr_t raw[8];
    };
    // Equipment containers (Container*: vtable[7] getItem(int) -> ItemStack*). Armor slots 0 helmet .. 3 boots.
    struct ActorEquipmentComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0xB06141A9;
        uintptr_t hand, armor;
    };
    // Where an actor looks (degrees), and its head's yaw. LocalPlayer::sendInput reports both to the server.
    struct ActorRotationComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x75DF36B7;
        float pitch, yaw, previousPitch, previousYaw;
    };
    struct ActorHeadRotationComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0xBABE7211;
        float yaw, previousYaw;
    };
    // MinecraftCamera::CameraComponent of a camera entity (cameras live in their own registry).
    struct CameraComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x4F6047C7;
        uint8_t raw[Off::kCameraComponentSize];
    };
    static_assert(sizeof(CameraComponent) == Off::kCameraComponentSize);
    // Component hashes = entt::hashed_string (32-bit FNV-1a) of the type name with its namespace, e.g.
    // "MoveInputComponent" -> 0x018B1887, so components without a known hash can be found by name.

    // The actor's registry (through a const reference: the non-const accessors create missing storages,
    // which would modify the game's registry from our thread).
    inline bool Registry(uintptr_t actor, const entt::basic_registry<EntityId>*& reg, EntityId& entity)
    {
        struct EntityContext
        {
            void* registry;
            entt::basic_registry<EntityId>* enttRegistry;
            EntityId entity;
        };
        EntityContext ctx{};
        if (!actor || !Read(reinterpret_cast<const void*>(actor + 0x8), &ctx, sizeof ctx) || !ctx.enttRegistry) return false;
        reg = ctx.enttRegistry, entity = ctx.entity;
        return true;
    }

    // The component of type T on an actor, nullptr if it has none (or the actor is gone).
    // The lookup is const; the component itself may be written (the game owns it, we change it in place).
    template <class T>
    T* TryGet(uintptr_t actor)
    {
        const entt::basic_registry<EntityId>* reg = nullptr;
        EntityId entity{};
        return Registry(actor, reg, entity) ? const_cast<T*>(reg->try_get<T>(entity)) : nullptr;
    }
    // Keeps an actor's body and head rotation as they are while a game function runs. LocalPlayer::_applyTurnDelta
    // needs it: besides telling the camera it adds the mouse turn to the head itself (0x4762235; in the
    // camera-relative control schemes it writes the body rotation too, 0x47620d4).
    class RotationHold
    {
    public:
        explicit RotationHold(uintptr_t actor) : m_body(TryGet<ActorRotationComponent>(actor)), m_head(TryGet<ActorHeadRotationComponent>(actor))
        {
            if (m_body) m_savedBody = *m_body;
            if (m_head) m_savedHead = *m_head;
        }
        ~RotationHold()
        {
            if (m_body) *m_body = m_savedBody;
            if (m_head) *m_head = m_savedHead;
        }
        RotationHold(const RotationHold&) = delete;
        RotationHold& operator=(const RotationHold&) = delete;

    private:
        ActorRotationComponent* m_body;
        ActorHeadRotationComponent* m_head;
        ActorRotationComponent m_savedBody{};
        ActorHeadRotationComponent m_savedHead{};
    };
    // Whether the actor has component T (for empty tag components).
    template <class T>
    bool Has(uintptr_t actor)
    {
        const entt::basic_registry<EntityId>* reg = nullptr;
        EntityId entity{};
        return Registry(actor, reg, entity) && reg->all_of<T>(entity);
    }
}
