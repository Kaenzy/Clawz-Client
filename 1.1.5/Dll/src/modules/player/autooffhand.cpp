// No Auto Offhand (autoplace.h). A shift-click calls ContainerManagerController::handleAutoPlace, vtable[7]
// (this, amount, group name, slot, list of slot groups, results): 0x1408FA570 for most screens; the inventory (0x1408FE3E0),
// anvil (0x1408F1EB0) and trading (0x140908390) have their own, which read the list too before they call that one.
#include "autoplace.h"
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    std::atomic<bool> s_on = false;

    using PlaceFn = void(__fastcall*)(void* self, int amount, const void* group, int slot, const AutoPlace::List* groups, void* results);
    PlaceFn oPlace[4];
    template <int N> void __fastcall hkPlace(void* self, int amount, const void* group, int slot, const AutoPlace::List* groups, void* results)
    {
        if (!s_on) return oPlace[N](self, amount, group, slot, groups, results);
        const AutoPlace::WithoutLeftHand rest(groups);
        static std::atomic<bool> logged = false;
        if (rest.Changed() && !logged.exchange(true)) Log("autooffhand: left hand skipped");
        oPlace[N](self, amount, group, slot, rest.Get(), results);
    }

    class NoAutoOffhand : public Module
    {
    public:
        NoAutoOffhand() : Module("No Auto Offhand", "Shift-click puts items in your inventory, never in your left hand", Category::Misc) {}
        void OnEnable() override { s_on = true; }
        void OnDisable() override { s_on = false; }
    };

    template <int N> bool HookPlace(const char* type)
    {
        void** vtable = Game::FindVTable(type);
        return vtable && Hook(vtable[7], &hkPlace<N>, reinterpret_cast<void**>(&oPlace[N]), type);
    }
}

Module* CreateNoAutoOffhand()
{
    auto* m = new NoAutoOffhand();
    const bool base = HookPlace<0>(".?AVContainerManagerController@@"), inventory = HookPlace<1>(".?AVCraftingContainerManagerController@@"),
               anvil = HookPlace<2>(".?AVAnvilContainerManagerController@@"), trade = HookPlace<3>(".?AVTradeContainerManagerController@@");
    m->available = base && inventory && anvil && trade;
    return m;
}
