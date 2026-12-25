// Chunk Fix: 1.1.5 loses chunks at the edge of the view while you move, and never gets them back until you walk
// far away and return. No mesh is built for a hole's eight neighbours either (they need all of theirs).
//
// The client's chunk view (chunkview.h) keeps chunks that left the circle but not the square around it. At the
// next recentre the keep test (0x140B80E70) measures from the centre before the move, so these corner chunks are
// thrown away even when the new circle covers them again, and the fill right after (0x140B7DC90) creates them
// empty. The server recentres its own view at its own moments: a chunk that never left that one counts as sent and
// isn't sent again. The client keeps just one chunk more than the server sends, too little to hide the difference.
//
// With kMargin more, everything the server counts as sent stays well inside the client's circle wherever the two
// centres are (simulated: no loss up to elytra speed at 8 to 60 chunks; two more still lost some). Only the data is
// kept longer: Player +0x1574, which limits what is drawn, stays as it is.
//
// Second repair (hkResume): water and glass faces are no longer sorted once the app has been minimised.
#include "common.h"
#include "chunkview.h"
#include "packs.h"
#ifdef CLAWZ_DEV
#include <set>
#endif

namespace
{
    using namespace ModuleUtil;

    constexpr int kMargin = 3; // chunks

    // The level renderer lr sorts the see-through faces of chunks with a set of buffers: vector at +0x638, +0x42C of
    // them. Its handler for the app being suspended frees them, but only the constructor makes them: after a resume
    // nothing is sorted any more and faces hide others behind them. Applying a resource pack uses both handlers too.
    using RendererFn = void(__fastcall*)(uintptr_t lr);
    RendererFn oResume, s_makeSortBuffers;
    int SortBuffers(uintptr_t lr)
    {
        uintptr_t v[2] = {};
        return Game::Read(lr + 0x638, v) ? int((v[1] - v[0]) / 8) : 0;
    }
    void __fastcall hkResume(uintptr_t lr)
    {
        oResume(lr);
        if (SortBuffers(lr) < *reinterpret_cast<int*>(lr + 0x42C)) s_makeSortBuffers(lr);
    }

    class ChunkFix : public Module
    {
    public:
        ChunkFix() : Module("Chunk Fix", "Stops far chunks from going missing while you move", Category::Misc) { enabled = true; }
        void OnFrame() override
        {
            const uintptr_t lr = m_checked ? 0 : Packs::LevelRendererPlayer();
            if (!lr) return;
            m_checked = true; // the game may have been minimised before the client was there
            if (s_makeSortBuffers && !SortBuffers(lr)) s_makeSortBuffers(lr);
        }

    private:
        bool m_checked = false;
    };
    ChunkFix* s_fix = nullptr;
    uintptr_t s_localPlayerVt = 0;

#ifdef CLAWZ_DEV
    std::atomic<int> s_moves{0}, s_emptied{0}; // recentres of the client's view; loaded chunks they left empty
#endif

    using MoveViewFn = void(__fastcall*)(uint8_t* view, const float* pos, float minMove);
    MoveViewFn oMoveView;

    void Move(uint8_t* view, const float* pos, float minMove)
    {
#ifdef CLAWZ_DEV
        const uintptr_t v = reinterpret_cast<uintptr_t>(view), owner = *reinterpret_cast<uintptr_t*>(view + ChunkView::kOwner);
        ChunkView before, after;
        std::vector<std::pair<int, int>> loaded;
        if (owner && *reinterpret_cast<uintptr_t*>(owner) == s_localPlayerVt && before.Read(v) && std::hypot(before.last[0] - pos[0], before.last[2] - pos[2]) >= minMove)
            before.Each([&](int x, int z, uintptr_t c) { if (ChunkView::State(c) == ChunkView::kLoaded) loaded.push_back({x, z}); });
        oMoveView(view, pos, minMove);
        if (loaded.empty() || !after.Read(v)) return;
        ++s_moves;
        std::string list;
        int lost = 0;
        for (const auto& [x, z] : loaded)
            if (const uintptr_t c = after.At(x, z); c && ChunkView::State(c) != ChunkView::kLoaded)
                if (char b[32]; ++lost <= 12) snprintf(b, sizeof b, " %d,%d", x, z), list += b;
        s_emptied += lost;
        if (lost) Log("chunkfix: recentre %d,%d -> %d,%d emptied %d loaded chunks:%s", before.Cx(), before.Cz(), after.Cx(), after.Cz(), lost, list.c_str());
#else
        oMoveView(view, pos, minMove);
#endif
    }

    // Every change of the radius (join, render distance, the server's limit) calls this right after writing it.
    void __fastcall hkMoveView(uint8_t* view, const float* pos, float minMove)
    {
        const uintptr_t owner = *reinterpret_cast<uintptr_t*>(view + ChunkView::kOwner);
        if (!owner || *reinterpret_cast<uintptr_t*>(owner) != s_localPlayerVt || view[ChunkView::kLocked]) return Move(view, pos, minMove);
        int& radius = *reinterpret_cast<int*>(view + ChunkView::kRadius);
        const int want = (*reinterpret_cast<int*>(owner + 0x1574) + (s_fix->enabled ? kMargin : 0)) * 16;
        if (radius == want) return Move(view, pos, minMove);
        // New size. The old circle's test would drop corner chunks once more here: use the square for this move.
        radius = want;
        const auto* cells = reinterpret_cast<uintptr_t*>(view + ChunkView::kCells);
        uint8_t& circle = view[ChunkView::kCircle];
        const uint8_t shape = circle;
        const bool filled = cells[0] != cells[1]; // the first move builds the grid and sets the shape itself
        if (filled) circle = 0;
        Move(view, pos, 0.f);
        if (filled) circle = shape;
        static int logged = 0;
        if (logged != want) Log("chunkfix: client keeps %d chunks around the player", (logged = want) / 16);
    }

#ifdef CLAWZ_DEV
    std::atomic<bool> s_auditWanted{false};
    char s_auditLabel[32] = {};
    uintptr_t FindChunk(uintptr_t owner, int x, int z) // the owner's dimension's ChunkSource, vtable[1] = lookup without creating
    {
        uintptr_t region = 0, dim = 0, src = 0, vt = 0, fn = 0;
        if (!Game::Read(owner + 0xD8, region) || !region || !Game::Read(region + 0x20, dim) || !dim || !Game::Read(dim + 0x180, src) || !src ||
            !Game::Read(src, vt) || !Game::Read(vt + 8, fn) || !fn)
            return 0;
        const int pos[2] = {x, z};
        return reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t, const int*)>(fn)(src, pos);
    }
#endif
}

#ifdef CLAWZ_DEV
// clawz.page "chunkaudit[:label]": compares every column of the integrated server's send view with what the client
// holds, on the server's own tick (called from the send pass, performance.cpp; [begin, end) = its queue). A hole = the
// server finished the column and no longer has it queued (so it counts as sent), and the client's is empty.
void ChunkAudit(const char* label)
{
    strncpy_s(s_auditLabel, *label == ':' ? label + 1 : label, _TRUNCATE);
    s_auditWanted = true;
}
void ChunkAuditTick(uint8_t* player, uintptr_t begin, uintptr_t end)
{
    if (!s_auditWanted.exchange(false)) return;
    const uintptr_t server = reinterpret_cast<uintptr_t>(player), client = Game::LocalPlayer();
    uintptr_t cv = 0, sv = 0;
    ChunkView c, s;
    if (!client || !Game::Read(client + 0x13B8, cv) || !Game::Read(server + 0x1640, sv) || !c.Read(cv) || !s.Read(sv))
    {
        Log("chunkaudit: views not readable");
        return;
    }
    std::set<std::pair<int, int>> queued;
    for (uintptr_t at = begin; at < end; at += 16)
        if (int e[3]; Game::Read(at, e)) queued.insert({e[1], e[2]});
    float eye[3] = {};
    Game::Read(client + 0x88, eye);
    int clientColumns = 0, filled = 0, waiting = 0, holes = 0, outside = 0;
    c.Each([&](int, int, uintptr_t) { ++clientColumns; });
    std::string list, waits;
    s.Each([&](int x, int z, uintptr_t chunk) {
        if (ChunkView::State(chunk) != ChunkView::kLoaded || queued.count({x, z}))
        {
            if (char b[48]; ++waiting <= 24) snprintf(b, sizeof b, " %d,%d(state %d%s)", x, z, ChunkView::State(chunk), queued.count({x, z}) ? " queued" : ""), waits += b;
            return;
        }
        const uintptr_t held = FindChunk(client, x, z);
        if (ChunkView::State(held) == ChunkView::kLoaded) { ++filled; return; }
        if (!held) { ++outside; return; } // not in the client's view (yet): the data waits in the stash or was dropped
        if (char b[64]; ++holes <= 40) snprintf(b, sizeof b, " %d,%d(%.1f)", x, z, hypot(x - floor(eye[0] / 16), z - floor(eye[2] / 16))), list += b;
    });
    Log("chunkaudit %s: player %.0f %.0f %.0f | client centre %d,%d radius %d, %d columns | server centre %d,%d radius %d | recentres %d, loaded chunks emptied %d",
        s_auditLabel, eye[0], eye[1], eye[2], c.Cx(), c.Cz(), c.radius / 16, clientColumns, s.Cx(), s.Cz(), s.radius / 16, s_moves.exchange(0), s_emptied.exchange(0));
    Log("chunkaudit %s: %d filled, %d waiting (queue %zu), %d outside the client's view, %d HOLES%s", s_auditLabel, filled, waiting, queued.size(), outside, holes, list.c_str());
    if (waiting) Log("chunkaudit %s: waiting:%s", s_auditLabel, waits.c_str());
    if (const uintptr_t lr = Packs::LevelRendererPlayer())
    {
        int wanted = 0, builders = 0;
        uintptr_t idle[2] = {};
        Game::Read(lr + 0x42C, wanted), Game::Read(lr + 0x698 + 0x14, builders), Game::Read(lr + 0x698 + 0x870, idle);
        Log("chunkaudit %s: sort buffers %d of %d, idle mesh builders %d of %d", s_auditLabel, SortBuffers(lr), wanted, int((idle[1] - idle[0]) / 8), builders);
        float fog[3] = {}, view = 0.f, eye[3] = {};
        int distance = 0, grid[6] = {}, steps = 0;
        Game::Read(lr + 0x3F0, fog), Game::Read(lr + 0x420, distance), Game::Read(lr + 0x428, view), Game::Read(lr + 0x57C, eye), Game::Read(lr + 0x4F0, grid), Game::Read(lr + 0x698 + 8, steps);
        Log("chunkaudit %s: draw radius %.1f (fog %.1f..%.1f), render distance %d, view %.1f, eye %.1f %.1f %.1f, grid %d,%d,%d..%d,%d,%d, up to %d steps", s_auditLabel,
            fog[0], fog[1], fog[2], distance, view, eye[0], eye[1], eye[2], grid[0], grid[1], grid[2], grid[3], grid[4], grid[5], steps);
    }
}
#endif

Module* CreateChunkFix()
{
    s_fix = new ChunkFix();
    s_localPlayerVt = reinterpret_cast<uintptr_t>(Game::FindVTable(".?AVLocalPlayer@@"));
    uint8_t* p = s_localPlayerVt ? Modules::FindPattern("48 8B C4 57 48 81 EC C0 01 00 00 48 C7 44 24 60 FE FF FF FF 48 89 58 08 48 89 70 10 0F 29 70 E8 "
                                                        "0F 29 78 D8 0F 28 DA 48 8B F1 80 B9 6C 01 00 00 00 0F 85") : nullptr;
    s_fix->available = Hook(p, &hkMoveView, reinterpret_cast<void**>(&oMoveView), "chunk view move");
    s_makeSortBuffers = reinterpret_cast<RendererFn>(Modules::FindPattern("40 57 48 83 EC 30 48 C7 44 24 28 FE FF FF FF 48 89 5C 24 48 48 89 74 24 50 8B 81 2C 04 00 00"));
    if (s_makeSortBuffers)
        Hook(Modules::FindPattern("40 53 48 83 EC 20 48 8B D9 48 81 C1 98 06 00 00 E8 ?? ?? ?? ?? B2 01"), &hkResume, reinterpret_cast<void**>(&oResume), "level renderer resume");
    return s_fix;
}
