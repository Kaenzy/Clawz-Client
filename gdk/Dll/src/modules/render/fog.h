#pragma once
#include <atomic>

// No Render's "No fog" goes through the Fog module's hook: 0 off, 1 removed, 2 only in the distance.
namespace FogControl { inline std::atomic<int> noFog = 0; }
