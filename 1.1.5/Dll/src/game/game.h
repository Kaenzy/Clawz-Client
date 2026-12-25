#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// Access to Minecraft 1.1.5 game objects (offsets from reverse engineering, see comments in game.cpp).
namespace Game
{
    void Init(); // resolve vtables and globals; call once at startup

    // Copy memory without crashing on a bad pointer.
    bool Read(const void* src, void* dst, size_t size);
    template <class T>
    bool Read(uintptr_t address, T& out) { return Read(reinterpret_cast<const void*>(address), &out, sizeof(T)); }

    // Same for writes (game objects that may have been freed).
    bool Write(void* dst, const void* src, size_t size);
    template <class T>
    bool Write(uintptr_t address, const T& value) { return Write(reinterpret_cast<void*>(address), &value, sizeof(T)); }

    void** FindVTable(const char* rttiName); // primary vtable of a class by RTTI name (".?AVItem@@")

    // Options (std::map<OptionID, Option*>); float options keep min/max/value at +0x90/+0x94/+0x98.
    constexpr int kOptionFov = 0x21, kOptionGamma = 0x24;
    uint8_t* FindOption(int id);
    void SetOptionsMap(uint8_t** headerGlobal);

    // Shader constant object by buffer and name (e.g. "PerFrameConstants", "FOG_CONTROL"); 0 if not found.
    // Layout: data pointer +0x40 (float count at +0x30), pointing into the buffer's uploaded CPU copy.
    uintptr_t FindShaderConstant(const char* bufferName, const char* constantName);
    // Byte offset of a constant in its buffer (also for constants whose data pointer was redirected); ~0u = unknown.
    uint32_t ShaderConstantOffset(const char* bufferName, const char* constantName);

    // Game renderer seen by the FOV hook; the local player hangs off it.
    void SetGameRenderer(void* renderer);
    uintptr_t GameRendererPtr(); // 0 until the FOV hook has run
    uintptr_t LocalPlayer(); // 0 when not in a world

    struct Vec3 { float x, y, z; };
    bool PlayerPosition(Vec3& pos, float& yaw);
    bool PlayerRotation(float& yaw, float& pitch); // degrees

    struct ArmorPiece
    {
        bool present;
        char name[48];
        char id[48];           // internal item name ("iron_helmet"), names the icon file
        int damage, maxDamage; // maxDamage 0 = item without durability
    };
    bool PlayerArmor(ArmorPiece out[4]); // helmet, chestplate, leggings, boots
    // Internal name of the item in the selected hotbar slot ("torch"); false = empty hand / no player.
    bool HeldItem(char* id, size_t size);

    // Local player's inventory slots (Inventory items vector, every stack once; empty slots skipped).
    struct Stack
    {
        int id, aux, count; // Item +0x36 (block items < 256), ItemInstance aux / count
        char name[48];      // internal item name ("ender_pearl")
    };
    int Inventory(Stack* out, int max);
    bool HeldStack(Stack& out); // the stack in the selected hotbar slot

    // Server player list (tab list, Level +0x380): every listed player, also those out of render distance.
    struct ListedPlayer
    {
        uint64_t uuid[2];
        char name[96];          // as the server sent it (may hold § colors)
        uintptr_t skin = 0;     // skin RGBA pixels (in game memory, read with Game::Read), 0 = none
        size_t skinSize = 0;    // 64x32x4 or 64x64x4
    };
    int PlayerList(ListedPlayer* out, int max);
    bool PlayerUuid(uintptr_t player, uint64_t uuid[2]); // Player +0x1380

    // Players in the local player's level (Level +0x30/+0x38 vector of Player*), local player included.
    int Players(uintptr_t* out, int max);
    // Is this player in the server's player list (tab list, Level +0x380)? Servers spawn NPCs as players
    // but don't list them. 1 listed, 0 not listed, -1 unknown (no list to check: everyone counts as real).
    int InPlayerList(uintptr_t player);
    // A connected player, not a server NPC: has an account name (+0x1258; NPCs spawned by lobby plugins
    // have none) and isn't missing from the player list.
    bool RealPlayer(uintptr_t player);
    bool EntityName(uintptr_t entity, char* out, size_t size); // name tag (vtable +0x178); servers put ranks/levels in it
    bool PlayerUsername(uintptr_t player, char* out, size_t size); // account name (Player +0x1258)
    bool Health(uintptr_t mob, float& current, float& max);     // HEALTH attribute (vtable +0x780)
    bool OnGround(uintptr_t entity);                              // Entity +0x12E
    bool Sneaking(uintptr_t entity);                              // status flag 1 (synced data item 0)
    int Dimension(uintptr_t player);                              // 0 overworld, 1 nether, 2 end (Player +0x1464)
    // Local player's skin: RGBA pixels (64 x height, height 64 or 32), slim = Alex-style arms.
    bool PlayerSkin(std::string& rgba, int& height, bool& slim);

    // Int options (IntOption: max +0x90, min +0x94, value +0x98). Third person = 2 (0 first, 1 back, 2 front).
    constexpr int kOptionPerspective = 2;
}
