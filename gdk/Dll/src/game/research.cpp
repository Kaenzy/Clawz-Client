// Reverse-engineering aids for the 1.26 port (clawz.page commands), not used by modules:
//   "vtcount:<vtable rva>:<slots>:<object>" hooks every slot of a vtable for 3 s with pass-through
//   counters and logs which slots were called with `this` == object (hex address, 0 = any).
#include "ecs.h"
#include "game.h"
#include "menu.h"
#include "MinHook.h"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <array>
#include <string>
#include <thread>
#include <utility>

namespace
{
    constexpr int kMaxSlots = 512;
    using Fn = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
    Fn s_orig[kMaxSlots];
    std::atomic<int> s_calls[kMaxSlots], s_self[kMaxSlots];
    uintptr_t s_object;

    // Integer pass-through: arguments 1-8 (registers + stack) are forwarded; float arguments stay in
    // xmm registers untouched (no float code here), and a float result comes back in xmm0.
    template <int I>
    uintptr_t Thunk(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f, uintptr_t g, uintptr_t h)
    {
        s_calls[I].fetch_add(1, std::memory_order_relaxed);
        if (a == s_object || b == s_object) s_self[I].fetch_add(1, std::memory_order_relaxed);
        return s_orig[I](a, b, c, d, e, f, g, h);
    }

    template <size_t... I>
    constexpr auto MakeThunks(std::index_sequence<I...>) { return std::array<void*, sizeof...(I)>{reinterpret_cast<void*>(&Thunk<I>)...}; }
}
namespace
{
    const auto kThunks = MakeThunks(std::make_index_sequence<kMaxSlots>{});
}

static void VtableCount(std::string text)
{
    const char* args = text.c_str();
    unsigned long long rva = 0, object = 0;
    int slots = 0;
    if (sscanf_s(args, "%llx:%d:%llx", &rva, &slots, &object) < 2 || slots <= 0 || slots > kMaxSlots) return;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    void** vt = reinterpret_cast<void**>(base + rva);
    s_object = object;
    // Several slots can share one function: hook each function once.
    int owner[kMaxSlots];
    for (int i = 0; i < slots; ++i)
    {
        owner[i] = i;
        s_calls[i] = s_self[i] = 0;
        for (int j = 0; j < i; ++j)
            if (vt[j] == vt[i]) { owner[i] = j; break; }
        if (owner[i] == i && MH_CreateHook(vt[i], kThunks[i], reinterpret_cast<void**>(&s_orig[i])) == MH_OK) MH_EnableHook(vt[i]);
    }
    Sleep(3000);
    for (int i = 0; i < slots; ++i)
        if (owner[i] == i) MH_RemoveHook(vt[i]);
    Sleep(200);
    for (int i = 0; i < slots; ++i)
        if (owner[i] == i && s_calls[i])
            Log("vtcount: slot %d (rva %llx) calls %d, with object %d", i, reinterpret_cast<uintptr_t>(vt[i]) - base, s_calls[i].load(), s_self[i].load());
    Log("vtcount: done");
}

// Runs on its own thread: the counted functions may be the render thread's own.
void ResearchVtableCount(const char* args) { std::thread(VtableCount, std::string(args)).detach(); }

// clawz.page "probe": the local player's pointer fields whose targets start with plausible floats
// (how the ECS component pointers +0x218 / +0x220 / +0x228 were found).
void ResearchProbe()
{
    const uintptr_t p = Game::LocalPlayer();
    Log("probe: client instance %p, local player %p", reinterpret_cast<void*>(Game::ClientInstance()), reinterpret_cast<void*>(p));
    for (uintptr_t off = 0; p && off < 0x1800; off += 8)
    {
        uintptr_t v = 0;
        if (!Game::Read(p + off, v)) break;
        float f[12];
        if (v < 0x10000 || v > 0x7FFFFFFFFFFF || !Game::Read(reinterpret_cast<const void*>(v), f, sizeof f)) continue;
        bool interesting = false;
        for (int i = 0; i + 2 < 12; ++i)
            if (std::fabs(f[i]) > 0.5f && std::fabs(f[i]) < 100000.f && std::fabs(f[i + 1]) < 1000.f && std::fabs(f[i + 2]) > 0.5f &&
                std::fabs(f[i + 2]) < 100000.f)
                interesting = true;
        if (interesting)
            Log("probe: +%03llx -> %p : %.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f", off, reinterpret_cast<void*>(v), f[0], f[1],
                f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
    }
}

// clawz.page "rotlog": the player's body (pitch, yaw, previous) and head rotation, 20 times a second for 4 s.
void ResearchRotLog()
{
    std::thread([] {
        for (int i = 0; i < 80; ++i)
        {
            const uintptr_t p = Game::LocalPlayer();
            Game::ActorRotationComponent body{};
            Game::ActorHeadRotationComponent head{};
            Game::Read(Game::TryGet<Game::ActorRotationComponent>(p), &body, sizeof body);
            Game::Read(Game::TryGet<Game::ActorHeadRotationComponent>(p), &head, sizeof head);
            Log("rotlog: body %.2f %.2f (%.2f %.2f) head %.2f (%.2f)", body.pitch, body.yaw, body.previousPitch, body.previousYaw, head.yaw, head.previousYaw);
            Sleep(50);
        }
    }).detach();
}
