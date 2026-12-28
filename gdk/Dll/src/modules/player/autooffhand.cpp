// No Auto Offhand (autoplace.h). Every way of placing an item by itself (shift-click in the inventory, chests, crafting results...)
// ends in ContainerManagerController::_appendAutoPlaceOutputs, which turns the list of slot groups into slots.
// The screens look the list up inline in the newer builds, so it can't be changed earlier.
#include "autoplace.h"
#include "common.h"
#include "sigs.h"

namespace
{
    using namespace ModuleUtil;

    std::atomic<bool> s_on = false;

    // Returns how many of `amount` were placed.
    using AppendFn = int(__fastcall*)(void* self, void* request, const void* item, int amount, const AutoPlace::List* groups, int unknown);
    AppendFn oAppend;
    int __fastcall hkAppend(void* self, void* request, const void* item, int amount, const AutoPlace::List* groups, int unknown)
    {
        if (!s_on) return oAppend(self, request, item, amount, groups, unknown);
        const AutoPlace::WithoutLeftHand rest(groups);
        static std::atomic<bool> logged = false;
        if (rest.Changed() && !logged.exchange(true)) Log("autooffhand: left hand skipped");
        return oAppend(self, request, item, amount, rest.Get(), unknown);
    }

    class NoAutoOffhand : public Module
    {
    public:
        NoAutoOffhand() : Module("No Auto Offhand", "Shift-click puts items in your inventory, never in your left hand", Category::Misc) {}
        void OnEnable() override { s_on = true; }
        void OnDisable() override { s_on = false; }
    };
}

Module* CreateNoAutoOffhand()
{
    auto* m = new NoAutoOffhand();
    m->available = Hook(Sigs::Resolve(Sigs::AppendAutoPlace), &hkAppend, reinterpret_cast<void**>(&oAppend), "ContainerManagerController::_appendAutoPlaceOutputs");
    return m;
}
