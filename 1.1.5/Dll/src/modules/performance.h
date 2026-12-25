#pragma once
#include <atomic>
#include <cstdint>

// Shared between the Performance module (modules/render/performance.cpp) and the render profiler
// (gfx/profiler.cpp): what the integrated server's chunk sending did since the last Reset.
namespace PerfStats
{
    struct ChunkSending
    {
        std::atomic<uint32_t> ticks{0};          // send passes (one per server tick and player)
        std::atomic<uint32_t> ticksWithSends{0};
        std::atomic<uint32_t> sent{0};           // chunks serialized and sent
        std::atomic<uint32_t> notReady{0};       // the game's own "not yet" (chunk not generated / loaded)
        std::atomic<uint32_t> deferred{0};       // held back by Smooth chunk loading (sent a later tick)
        std::atomic<uint32_t> maxSentPerTick{0};
        std::atomic<uint64_t> sendTicks{0};      // QPC ticks inside sends that went out
        std::atomic<uint64_t> passTicks{0};      // QPC ticks in the whole send pass
        std::atomic<uint64_t> maxPassTicks{0};
        std::atomic<uint32_t> cap{0};            // ServerPlayer +0x15F4 (max chunk radius = vanilla chunks per tick)
        std::atomic<uint32_t> radius{0};         // ServerPlayer +0x163C (current chunk radius)
        std::atomic<uint32_t> maxQueue{0};       // longest queue seen (ServerPlayer +0x1650 vector)
    };
    ChunkSending& Chunks();

    // The main-thread task queue (Performance -> Pace background work).
    struct TaskQueue
    {
        std::atomic<uint32_t> calls{0};      // frames the queue was asked to run
        std::atomic<uint32_t> skipped{0};    // the game's own budget was <= 0 (nothing ran)
        std::atomic<uint32_t> limited{0};    // our frame-rate budget was lower than the game's
        std::atomic<uint64_t> runTicks{0};   // QPC ticks spent running tasks
        std::atomic<uint64_t> maxRunTicks{0};
        std::atomic<uint64_t> gameBudgetUs{0}, ourBudgetUs{0}; // sums over calls with tasks allowed
        std::atomic<uint32_t> targetFps{0};
    };
    TaskQueue& Tasks();
    void Reset();
}
