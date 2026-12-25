// Sneak Fix: on servers your sneak animation jitters (sneak, stand, sneak) when you sneak often: the
// client sets its sneak flag at once, then the server's SetEntityDataPacket echo (still holding the
// state from before your key press) overwrites it for a moment. The handler
// (LegacyClientNetworkHandler vtable +0x218 = 0x14047CF30: level->getEntity(packet +0x10) then
// SynchedEntityData(+0xF0)::assignValues(packet +0x18)) is wrapped: your own sneak bit (status flags
// int64 at +0x10 of synced-data item 0, bit 1) is put back after it, so your client stays in charge of it.
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    class SneakFix : public Module
    {
    public:
        SneakFix() : Module("Sneak Fix", "Stops your sneak from jittering on servers (seen in third person)", Category::Misc) {}
    };
    SneakFix* s_fix;

    uint64_t* LocalFlags()
    {
        const uintptr_t self = Game::LocalPlayer();
        uintptr_t begin = 0, end = 0, item = 0;
        if (!self || !Game::Read(self + 0xF0, begin) || !Game::Read(self + 0xF8, end) || end <= begin || !Game::Read(begin, item) || !item) return nullptr;
        return reinterpret_cast<uint64_t*>(item + 0x10);
    }

    using HandleFn = void(__fastcall*)(void* handler, void* source, void* packet);
    HandleFn oHandle;
    void __fastcall hkHandle(void* handler, void* source, void* packet)
    {
        uint64_t* flags = s_fix && s_fix->enabled ? LocalFlags() : nullptr;
        uint64_t before = 0;
        if (flags && !Game::Read(reinterpret_cast<uintptr_t>(flags), before)) flags = nullptr;
        oHandle(handler, source, packet);
        if (!flags || LocalFlags() != flags) return;
        constexpr uint64_t kSneak = 1ull << 1;
        uint64_t after = 0;
        if (Game::Read(reinterpret_cast<uintptr_t>(flags), after) && (after & kSneak) != (before & kSneak))
            Game::Write(reinterpret_cast<uintptr_t>(flags), (after & ~kSneak) | (before & kSneak));
    }
}

Module* CreateSneakFix()
{
    s_fix = new SneakFix();
    void** vtable = Game::FindVTable(".?AVLegacyClientNetworkHandler@@");
    s_fix->available = vtable && Hook(vtable[0x218 / 8], &hkHandle, reinterpret_cast<void**>(&oHandle), "SetEntityDataPacket handler");
    return s_fix;
}
