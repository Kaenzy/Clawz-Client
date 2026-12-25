// Freeze Fix: 1.1.5 can freeze forever (then crash) in its UI data binding. 0x140376710 (node, callback,
// bool) walks the dependency graph of UI variables (VariableRef) recursively and hands each node to a
// std::function that appends it to a vector (0x140377D30); the top-level call is 0x14017DF10. When the
// graph loops back on itself the walk never ends: the watchdog caught the game thread there for 15 s+
// (stack = 0x1403768F0 repeated, vector growth on top). The hook stops a branch that revisits a node
// already on the current path, and caps depth and total steps per walk (normal walks are far below).
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    class FreezeFix : public Module
    {
    public:
        FreezeFix() : Module("Freeze Fix", "Stops the game's UI from freezing in an endless update loop", Category::Misc) { enabled = true; }
    };
    FreezeFix* s_fix;

    constexpr int kMaxDepth = 256;
    constexpr int kMaxSteps = 200000;
    thread_local void* t_path[kMaxDepth];
    thread_local int t_depth = 0, t_steps = 0;
    std::atomic<int> s_cuts = 0;

    void Cut(const char* why)
    {
        if (s_cuts++ < 5) Log("freezefix: UI binding walk cut (%s, depth %d, steps %d)", why, t_depth, t_steps);
    }

    using WalkFn = void(__fastcall*)(void* node, void* callback, char all);
    WalkFn oWalk;
    void __fastcall hkWalk(void* node, void* callback, char all)
    {
        if (!s_fix || !s_fix->enabled)
        {
            oWalk(node, callback, all);
            return;
        }
        if (t_depth == 0) t_steps = 0; // a new top-level walk
        if (t_depth >= kMaxDepth) return Cut("too deep");
        if (++t_steps > kMaxSteps) return Cut("too many steps");
        for (int i = 0; i < t_depth; ++i)
            if (t_path[i] == node) return Cut("loop");
        t_path[t_depth++] = node;
        oWalk(node, callback, all);
        --t_depth;
    }
}

Module* CreateFreezeFix()
{
    s_fix = new FreezeFix();
    // Unique bytes 0x2E into the function: argument spills, then the node's flag test (byte +0x2C).
    uint8_t* p = Modules::FindPattern("41 0F B6 E8 44 88 44 24 20 48 8B C2 48 89 54 24 28 48 8B F1 48 89 54 24 38 0F B6 41 2C A8 02");
    s_fix->available = Hook(p ? p - 0x2E : nullptr, &hkWalk, reinterpret_cast<void**>(&oWalk), "UI binding walk");
    return s_fix;
}
