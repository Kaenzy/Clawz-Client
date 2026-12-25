#pragma once
#include <vector>

class Module;

// Toggle Sneak, Toggle Sprint, Auto Sprint, Anti-AFK (MoveInputHandler::tick hook; MinHook must be initialized).
std::vector<Module*> CreateMovementModules();
