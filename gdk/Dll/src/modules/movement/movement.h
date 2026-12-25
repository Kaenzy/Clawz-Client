#pragma once
#include <atomic>
#include <vector>

class Module;

// Toggle Sneak, Toggle Sprint, Auto Sprint (tickUpdateClientInput hook; MinHook must be initialized).
std::vector<Module*> CreateMovementModules();

namespace Movement
{
    extern std::atomic<bool> debugWalk; // clawz.page "walk:1": holds forward (testing without keys)
}
