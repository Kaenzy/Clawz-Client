// Performance: fixes for frame-time spikes found with the render profiler (gfx/profiler.h).
//
// Smooth chunk loading (single player / hosting): the game's integrated server runs on the render thread
// (MinecraftGame::update 0x1401312F0 ticks it, then renders). Each tick, ServerPlayer 0x140875EF0 (called by
// ServerPlayer vtable slot 291) sorts its queue of chunks to send (vector of 16-byte entries {dimension, x, z,
// sent flag +0xC} at +0x1650/+0x1658) and calls 0x140876080 (player, entry) -> bool for each until
// [+0x15F4] chunks went out. +0x15F4 is the max chunk radius (constructor argument; 0x140875E00 clamps the
// requested radius to it), so at a 60-chunk view up to ~60 chunks are serialized (BinaryDataOutput) in one
// tick: 5-10 ms extra on that frame. With the option on, a send pass stops sending once it spent the time
// budget (at least one chunk per pass); held-back chunks report "not sent", stay queued and go out next tick,
// exactly like chunks the game itself isn't ready to send yet. Servers you join send chunks themselves, so
// this only matters in your own worlds.
//
// Pace background work: right before Present, MinecraftGame::update (0x1401317DB) runs the main-thread task
// scheduler (singleton at 0x14192C108, built by 0x1407DE6A0) through 0x1407DF110(scheduler, elapsed this frame):
// budget = 1 / [+0x10] - 6 x average task time ([+0x40] sum / [+0x68] count, last 100) - elapsed, then
// 0x1407DEE10(scheduler, budget) runs tasks round-robin until the budget is spent (at least one when > 0, none
// when <= 0). Those tasks include finished chunk builds (RenderChunk::endRebuild 0x14054AD50 creates the mesh
// buffers). [+0x10] is 60 (constructor), so whenever work is queued (moving through the world) a frame is
// filled up to 1/60 s = 16.7 ms: a dropped frame at 144 Hz. With the option on, the budget is recomputed for the
// real frame rate (refresh rate of the game's monitor, or the Unlock FPS cap), never above the game's own
// budget and at least 0.5 ms whenever the game would run tasks, so nothing starves that wouldn't anyway.
#include "common.h"
#include "performance.h"

#ifdef CLAWZ_DEV
void ChunkAuditTick(uint8_t* player, uintptr_t begin, uintptr_t end); // chunkfix.cpp
#endif

namespace PerfStats
{
    ChunkSending& Chunks()
    {
        static ChunkSending s;
        return s;
    }
    TaskQueue& Tasks()
    {
        static TaskQueue s;
        return s;
    }
    void Reset()
    {
        ChunkSending& c = Chunks();
        for (auto* a : {&c.ticks, &c.ticksWithSends, &c.sent, &c.notReady, &c.deferred, &c.maxSentPerTick, &c.cap, &c.radius, &c.maxQueue}) a->store(0);
        for (auto* a : {&c.sendTicks, &c.passTicks, &c.maxPassTicks}) a->store(0);
        TaskQueue& t = Tasks();
        for (auto* a : {&t.calls, &t.skipped, &t.limited}) a->store(0);
        for (auto* a : {&t.runTicks, &t.maxRunTicks, &t.gameBudgetUs, &t.ourBudgetUs}) a->store(0);
    }
}

namespace
{
    using namespace ModuleUtil;

    class Performance : public Module
    {
    public:
        enum { kSmoothChunks, kChunkBudget, kPaceTasks };
        Performance() : Module("Performance", "Smoother frames at high render distances", Category::Render)
        {
            enabled = true; // both fixes measured as pure wins (RENDERING.md, Performance section)
            settings.push_back(Setting::MakeToggle("Smooth chunk loading", true)
                                   .Desc("Your own worlds: sends new chunks a few per tick instead of dozens in one frame. Fewer stutters while exploring, chunks fill in a bit more gradually"));
            settings.push_back(Setting::MakeSlider("Chunk time per tick", 2.f, 1.f, 10.f, "%.0f ms").Under(kSmoothChunks)
                                   .Desc("Lower = smoother, higher = chunks load faster"));
            settings.push_back(Setting::MakeToggle("Pace background work", true)
                                   .Desc("The game fills frames up to 60 fps timing with queued work (new chunk meshes). This keeps it within your real frame rate, so high refresh rates stay smooth"));
        }
        bool SmoothChunks() const { return enabled && available && chunksHooked && settings[kSmoothChunks].on; }
        float ChunkBudgetMs() const { return settings[kChunkBudget].value; }
        bool PaceTasks() const { return enabled && available && tasksHooked && settings[kPaceTasks].on; }
        bool chunksHooked = false, tasksHooked = false;

        void OnFrame() override; // present thread: follows the frame rate target
    };
    Performance* s_perf = nullptr;

    LONGLONG Qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
    const double s_qpcPerMs = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart) / 1000.0; }();

    void Max(std::atomic<uint32_t>& a, uint32_t v) { for (uint32_t c = a.load(); v > c && !a.compare_exchange_weak(c, v);) {} }
    void Max(std::atomic<uint64_t>& a, uint64_t v) { for (uint64_t c = a.load(); v > c && !a.compare_exchange_weak(c, v);) {} }

    // Current send pass (server thread = render thread; one pass at a time).
    bool s_inPass = false;
    LONGLONG s_passSpent = 0, s_passBudget = 0;
    uint32_t s_passSent = 0;

    using SendPassFn = void(__fastcall*)(uint8_t* player);
    SendPassFn oSendPass;
    void __fastcall hkSendPass(uint8_t* player)
    {
        PerfStats::ChunkSending& st = PerfStats::Chunks();
        s_inPass = true;
        s_passSpent = 0;
        s_passSent = 0;
        s_passBudget = s_perf && s_perf->SmoothChunks() ? static_cast<LONGLONG>(s_perf->ChunkBudgetMs() * s_qpcPerMs) : 0;
        uint32_t cap = 0, radius = 0;
        uintptr_t begin = 0, end = 0;
        Game::Read(reinterpret_cast<uintptr_t>(player) + 0x15F4, cap);
        Game::Read(reinterpret_cast<uintptr_t>(player) + 0x163C, radius);
        Game::Read(reinterpret_cast<uintptr_t>(player) + 0x1650, begin);
        Game::Read(reinterpret_cast<uintptr_t>(player) + 0x1658, end);
#ifdef CLAWZ_DEV
        ChunkAuditTick(player, begin, end);
#endif
        const LONGLONG t0 = Qpc();
        oSendPass(player);
        const LONGLONG dt = Qpc() - t0;
        s_inPass = false;
        st.ticks.fetch_add(1);
        if (s_passSent) st.ticksWithSends.fetch_add(1);
        Max(st.maxSentPerTick, s_passSent);
        st.passTicks.fetch_add(dt);
        Max(st.maxPassTicks, static_cast<uint64_t>(dt));
        st.cap = cap;
        st.radius = radius;
        if (end >= begin) Max(st.maxQueue, static_cast<uint32_t>((end - begin) / 16));
    }

    using TrySendFn = bool(__fastcall*)(uint8_t* player, uint8_t* entry);
    TrySendFn oTrySend;
    bool __fastcall hkTrySend(uint8_t* player, uint8_t* entry)
    {
        PerfStats::ChunkSending& st = PerfStats::Chunks();
        if (s_inPass && s_passBudget > 0 && s_passSent >= 1 && s_passSpent >= s_passBudget)
        {
            st.deferred.fetch_add(1);
            return false; // stays queued (sent flag stays 0), retried next tick
        }
        const LONGLONG t0 = Qpc();
        const bool sent = oTrySend(player, entry);
        const LONGLONG dt = Qpc() - t0;
        if (s_inPass) s_passSpent += dt;
        if (sent)
        {
            ++s_passSent;
            st.sent.fetch_add(1);
            st.sendTicks.fetch_add(dt);
        }
        else st.notReady.fetch_add(1);
        return sent;
    }
}

namespace
{
    // Frame rate the frame budget should fit: the Unlock FPS cap when there is one, else the refresh rate of
    // the monitor showing the game. Refreshed every 2 s on the present thread.
    std::atomic<double> s_targetFrameSec{1.0 / 60.0};

    int MonitorRefresh()
    {
        HWND wnd = static_cast<HWND>(State::gameWindow.load());
        HMONITOR mon = MonitorFromWindow(wnd ? wnd : GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof mi;
        DEVMODEW dm{};
        dm.dmSize = sizeof dm;
        if (mon && GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
            return static_cast<int>(dm.dmDisplayFrequency);
        return 60;
    }

    using RunTasksFn = bool(__fastcall*)(uint8_t* queue, double budget);
    RunTasksFn oRunTasks;
    bool __fastcall hkRunTasks(uint8_t* queue, double budget)
    {
        PerfStats::TaskQueue& st = PerfStats::Tasks();
        st.calls.fetch_add(1);
        if (budget <= 0.0)
        {
            st.skipped.fetch_add(1);
            return oRunTasks(queue, budget);
        }
        double use = budget;
        int gameFps = 0;
        uint64_t count = 0;
        double sum = 0.0;
        if (s_perf && s_perf->PaceTasks() && Game::Read(reinterpret_cast<uintptr_t>(queue) + 0x10, gameFps) && gameFps > 0 &&
            Game::Read(reinterpret_cast<uintptr_t>(queue) + 0x68, count) && Game::Read(reinterpret_cast<uintptr_t>(queue) + 0x40, sum))
        {
            // Undo the game's formula to get the time already spent this frame, then redo it for our target.
            const double reserve = count ? 6.0 * sum / static_cast<double>(count) : 0.0;
            const double elapsed = 1.0 / gameFps - reserve - budget;
            const double ours = s_targetFrameSec.load() - reserve - elapsed;
            use = std::clamp(ours, 0.0005, budget);
            if (use < budget) st.limited.fetch_add(1);
        }
        st.gameBudgetUs.fetch_add(static_cast<uint64_t>(budget * 1e6));
        st.ourBudgetUs.fetch_add(static_cast<uint64_t>(use * 1e6));
        const LONGLONG t0 = Qpc();
        const bool ran = oRunTasks(queue, use);
        const LONGLONG dt = Qpc() - t0;
        st.runTicks.fetch_add(dt);
        Max(st.maxRunTicks, static_cast<uint64_t>(dt));
        return ran;
    }
}

void Performance::OnFrame()
{
    static double next = 0.0;
    const double now = Seconds();
    if (now < next) return;
    next = now + 2.0;
    int fps = MonitorRefresh();
    if (State::vsyncOff && State::fpsLimit > 0.f) fps = static_cast<int>(State::fpsLimit.load());
    fps = std::clamp(fps, 30, 1000);
    s_targetFrameSec = 1.0 / fps;
    PerfStats::Tasks().targetFps = fps;
}

Module* CreatePerformance()
{
    s_perf = new Performance();
    uint8_t* pass = Modules::FindPattern("48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 50 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 40 48 8B 91 58 16 00 00");
    uint8_t* send = Modules::FindPattern("40 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F0 48 81 EC 10 01 00 00 48 C7 44 24 48 FE FF FF FF 48 89 9C 24 60 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 00 48 8B FA 4C 8B F9 33 F6 89 74 24 20 8B 1A 48 8B 01 FF 90 E8 03 00 00");
    const bool a = Hook(pass, &hkSendPass, reinterpret_cast<void**>(&oSendPass), "server chunk send pass");
    const bool b = Hook(send, &hkTrySend, reinterpret_cast<void**>(&oTrySend), "server chunk send");
    s_perf->chunksHooked = a && b;
    uint8_t* run = Modules::FindPattern("40 57 48 81 EC D0 00 00 00 44 0F 29 4C 24 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 48 0F 57 C0 44 0F 28 C9 66 0F 2F C8 48 8B F9");
    s_perf->tasksHooked = Hook(run, &hkRunTasks, reinterpret_cast<void**>(&oRunTasks), "main-thread task scheduler");
    s_perf->available = s_perf->chunksHooked || s_perf->tasksHooked;
    return s_perf;
}
