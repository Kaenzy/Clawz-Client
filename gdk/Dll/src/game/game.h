#pragma once
#include "offsets.h"
#include <cstddef>
#include <cstdint>
#include <vector>
#include <string>

// Access to Minecraft Bedrock (GDK versions) game objects; offsets named here are 1.26.51's, the version's are in offsets.h. No RTTI for game classes and ASLR: code is
// found by byte signatures (Game::Find), data through offsets documented in game.cpp.
namespace Game
{
    void Init();  // resolve signatures once at startup (MinHook initialized)
    void Frame(); // render thread, every frame before the modules run
    void OnGameThread(void (*fn)()); // called once per ClientInstance frame, on the thread the game itself runs on
    void Shutdown();
    uintptr_t Base(); // exe image base (RVAs in game.cpp are relative to it)

    // Copy memory without crashing on a bad pointer.
    bool Read(const void* src, void* dst, size_t size);
    template <class T>
    bool Read(uintptr_t address, T& out) { return Read(reinterpret_cast<const void*>(address), &out, sizeof(T)); }
    bool Write(void* dst, const void* src, size_t size);
    template <class T>
    bool Write(uintptr_t address, const T& value) { return Write(reinterpret_cast<void*>(address), &value, sizeof(T)); }

    // First match of an IDA-style signature ("48 8B ?? 05") in the exe's code; nullptr if none.
    uint8_t* Find(const char* signature);
    std::vector<uint8_t*> FindAll(const char* signature); // every match (slow: a full scan each call)
    // Named signature: the match (rel < 0) or the target of the rel32 at match + rel. Found addresses are
    // cached in sigs.cache (re-verified against the pattern on load, so a game update just rescans).
    uint8_t* Sig(const char* name, const char* pattern, int rel = -1);
    // Target of a rel32 (call / jmp / rip-relative operand) whose 4 bytes start at `at`.
    inline uint8_t* Rel32(uint8_t* at) { return at ? at + 4 + *reinterpret_cast<int32_t*>(at) : nullptr; }

    // Thread that runs the client level's tick (MultiPlayerLevel::_subTick). In singleplayer the built-in
    // server ticks its own level / dimensions on another thread: client-only visual changes check this.
    unsigned long ClientTickThread();

    uintptr_t ClientInstance(); // captured by a per-frame ClientInstance virtual; 0 until then
    uintptr_t LocalPlayer();    // 0 when not in a world (refreshed every frame by Frame())

    struct Vec3 { float x, y, z; };
    bool PlayerPosition(Vec3& pos, float& yaw); // eye position (feet + 1.62), yaw in degrees
    bool PlayerRotation(float& yaw, float& pitch);
    bool PlayerVelocity(Vec3& v); // movement this tick (blocks)
    // MSVC std::string at an address (empty when unreadable).
    std::string ReadString(uintptr_t address);
    // Health from the actor's AttributesComponent (attribute id 7; instance 0x80 bytes: max +0x78, value +0x7C).
    bool Health(uintptr_t actor, float& hp, float& maxHp);
    // Ticks the actor still shows as hurt (counts down from 10; 0 = not hurt or not a mob).
    // Mob +0x428 MobHurtTimeComponent* -> int. (Actor +0x19C, used before, is mInvulnerableTime.)
    int HurtTime(uintptr_t actor);
    // Dimension of the actor (Actor shared_ptr<Dimension>, mId int +0x1A0): 0 overworld, 1 nether,
    // 2 the end, 3+ custom, -1 unknown.
    int Dimension(uintptr_t actor);
    // Name tag (server ranks, extra lines, § codes) via Actor::getNameTag; false when empty.
    bool EntityName(uintptr_t actor, char* out, size_t size);
    // Account name (Player +0xBC0 std::string).
    bool PlayerUsername(uintptr_t player, char* out, size_t size);
    // Names in the server's player list (Level +0x4E0 -> unordered_map<UUID, PlayerListEntry>, entry name +0x18).
    void PlayerListNames(uintptr_t level, std::vector<std::string>& out);
    // A real player: has an account name that is in the player list (server NPCs aren't).
    bool RealPlayer(uintptr_t player);
    // The server's player list (also players out of render distance).
    struct ListedPlayer
    {
        uint64_t uuid[2];
        std::string name;    // may carry § codes / ranks
        uintptr_t skinImpl;  // SerializedSkinRef impl (game/skinmodel.h), 0 = none
        uintptr_t skinRef;   // where the entry keeps the SerializedSkinRef
        int64_t actorId;     // ActorUniqueID
        uintptr_t skinData;  // its pixel buffer: changes when the skin does
    };
    int PlayerList(ListedPlayer* out, int max);

    // Items. ItemStack (0x98): Item** +8, aux +0x20, count +0x22, valid +0x23; Item: id std::string +0xD8
    // ("diamond_helmet", no namespace), vtable +0x24*8 getMaxDamage; damage via ItemStackBase::getDamageValue.
    struct Stack
    {
        int aux, count;
        char name[64];         // item id without namespace ("ender_pearl")
        int damage, maxDamage; // maxDamage 0 = item without durability
        bool block;            // a block item (ItemStack +0x18 Block* set)
    };
    bool ReadStack(uintptr_t itemStack, Stack& out); // false = empty / invalid
    struct ArmorPiece
    {
        bool present;
        char name[48];
        char id[48];           // internal item name ("iron_helmet"), names the icon file
        int damage, maxDamage;
    };
    bool PlayerArmor(ArmorPiece out[4]); // helmet, chestplate, leggings, boots
    // Local player's inventory (PlayerInventory Player +0x5B8 -> Inventory +0xB8, slots 0..35; hotbar 0..8,
    // selected slot +0x10). Empty slots skipped.
    int Inventory(Stack* out, int max);
    bool HeldStack(Stack& out);
    int SelectedSlot(); // hotbar slot 0..8, -1 = no player
    bool HeldItem(char* id, size_t size);
}
