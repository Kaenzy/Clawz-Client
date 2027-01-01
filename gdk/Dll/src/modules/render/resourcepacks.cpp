// Switch resource packs while playing, with Minecraft's own list (Settings > Global Resources).
// 1. The game keeps the list closed in a world: those checks are patched.
// 2. A changed list stays in the menu: the game writes it to global_resource_packs.json one change late and never
//    applies it in a world. When settings is closed, the list is saved and read again. The pack manager then asks its
//    listeners before it composes the new stack: in a world the game says no, except for us.
// 3. The reload is the game's own. While it runs the last picture stays on the screen (PackCover). When all load
//    tasks are done the block textures are looked up again and the chunks rebuilt, then the picture goes.
// Facts: RENDERING.md, "Resource packs in a world".
#include "common.h"
#include <intrin.h>
#include "packcover.h"
#include "skinwear.h"
#include "uitree.h"

#if CLAWZ_PACK_SWITCH && !defined(CLAWZ_HOST)
#define PACKS_LIVE 1
namespace PackMaterials { void Rebind(uintptr_t game, uintptr_t level); }

namespace
{
    using Tick = int (*)(void*);
    using Invalid = bool (*)(void*);
    Tick tick;
    Invalid invalid;
    std::atomic<bool> active{false}, reread{false};
    std::atomic<uintptr_t> list{0};      // PackManagerContentSource of the global packs, once its page was open
    std::atomic<ULONGLONG> pageOpen{0};  // when the page last ran, 0 = not since the list was applied
    thread_local bool composing = false;

    template <class R, class... A>
    R Call(uintptr_t address, A... args) { return reinterpret_cast<R (*)(A...)>(address)(args...); }
    uintptr_t Ptr(uintptr_t object, uintptr_t offset = 0)
    {
        uintptr_t value = 0;
        return object && Game::Read(object + offset, value) ? value : 0;
    }

    struct Engine
    {
        uintptr_t base = Game::Base(), ci = 0, game = 0, manager = 0, loads = 0;
        bool Find()
        {
            ci = Game::ClientInstance();
            game = Ptr(ci, Off::kMinecraftGame);
            if (!game || Ptr(game) != base + Off::kMinecraftGameVtable) return false;
            manager = Ptr(game, Off::kPackManager), loads = Ptr(game, Off::kLoadManager);
            return manager && loads && Ptr(manager) == base + Off::kPackManagerVtable;
        }
        // Set by a new list, cleared when the stack is composed.
        bool Dirty() const
        {
            uint8_t dirty = 0;
            return Game::Read(manager + Off::kPackDirty, dirty) && dirty;
        }
        // The game's own question ("are the tasks of this kind done?"), for every kind.
        bool Loading() const
        {
            for (unsigned kind = 0; kind < 64; ++kind)
                if (!Call<bool>(base + Off::kLoadsDone, loads, kind)) return true;
            return false;
        }
        uintptr_t LevelRenderer(uintptr_t& level) const
        {
            level = Call<uintptr_t>(base + Off::kGetPackLevel, ci);
            const auto renderer = Ptr(ci, Off::kPackRenderer), player = Ptr(renderer, Off::kLevelRendererPlayer);
            return level && player && Ptr(player, Off::kRendererLevel) == level ? renderer : 0;
        }
    };

    // Chunk meshes: how many exist, how many are being built.
    struct Meshes
    {
        size_t built = 0, busy = 0;
        bool Count(uintptr_t renderer)
        {
            const auto list = Ptr(renderer, Off::kChunkCoordinators);
            auto entry = Ptr(list);
            for (int i = 0; entry && entry != list && i < 8; ++i, entry = Ptr(entry))
            {
                const auto chunks = Ptr(entry, 0x18), head = Ptr(chunks, Off::kChunkMap);
                auto node = Ptr(head);
                for (size_t n = 0; node && node != head && n < 262144; ++n, node = Ptr(node))
                {
                    const auto chunk = Ptr(node, 0x20), rep = Ptr(node, 0x28);
                    int uses = 0, idle = 0;
                    if (!chunk || !rep || !Game::Read(rep + 8, uses) || !uses || !Game::Read(chunk + Off::kChunkIdle, idle)) continue;
                    built += Ptr(chunk, Off::kChunkMesh) != 0;
                    busy += !(idle & 1);
                }
            }
            return list != 0;
        }
    };

    bool RebuildTerrain(const Engine& e)
    {
        uintptr_t level = 0;
        const auto renderer = e.LevelRenderer(level);
        const auto getter = Ptr(Ptr(level), Off::kLevelDataSlot * sizeof(uintptr_t));
        if (!renderer || getter != e.base + Off::kGetPackLevelData) return false;
        const auto data = Call<uintptr_t>(getter, level);
        if (!data) return false;
        Call<void>(e.base + Off::kReloadBlockTextures, e.manager, data + Off::kLevelExperiments);
        PackMaterials::Rebind(e.game, level);
        Call<void>(e.base + Off::kClearGraphicsCache, e.ci);
        Call<void>(e.base + Off::kRefreshClientTerrain, uintptr_t(0), e.ci); // marks every chunk as changed
        // The camera's own copies of the old meshes: they would show scrambled textures until each chunk's turn came.
        const auto camera = Ptr(renderer, Off::kLevelRendererPlayer);
        if (const auto reset = Ptr(Ptr(camera), Off::kCameraDeviceLostSlot * sizeof(uintptr_t)); reset == e.base + Off::kCameraDeviceLost)
            Call<void>(reset, camera);
        return true;
    }

    // The source whose list is saved in global_resource_packs.json (the first string of its data).
    bool IsGlobalList(uintptr_t source)
    {
        if (!source || Ptr(source) != Game::Base() + Off::kPackSourceVtable) return false;
        const auto data = Ptr(source, Off::kPackSourceData);
        size_t length = 0;
        char name[27] = {};
        constexpr size_t kName = sizeof name - 1;
        return data && Game::Read(data + 0x10, length) && length > kName && length < 1024 &&
               Game::Read(Ptr(data) + length - kName, name) && !memcmp(name, "global_resource_packs.json", kName);
    }

    void SaveList(const Engine& e)
    {
        const uintptr_t source = list;
        if (IsGlobalList(source)) Call<void>(e.base + Off::kSavePackList, source);
        else Log("packs: the list is gone");
    }

    enum class Phase { Idle, Covering, Loading, Meshing };
    Phase phase = Phase::Idle;
    ULONGLONG started = 0, entered = 0;
    int calm = 0;
    size_t lastBuilt = 0;

    void Enter(Phase next) { phase = next, entered = GetTickCount64(), calm = 0, lastBuilt = 0; }
    void Finish(const char* how)
    {
        Log("packs: %s after %llu ms", how, GetTickCount64() - started);
        PackCover::End();
        Enter(Phase::Idle);
    }

    // Every frame on the game's thread.
    void Step()
    {
        if (g_unload || (phase == Phase::Idle && !pageOpen && !reread)) return;
        Engine e;
        if (!Game::LocalPlayer() || !e.Find())
        {
            if (phase != Phase::Idle) Finish("left the world");
            pageOpen = 0; // on the title screen the game applies the list itself
            return;
        }
        const auto now = GetTickCount64(), inPhase = now - entered;
        switch (phase)
        {
        case Phase::Idle:
            if (now - pageOpen < 250 || (UiTree::GameScreenOpen() && !UiTree::PauseScreenOpen())) return; // still in settings
            if (pageOpen.exchange(0)) SaveList(e);
            reread = false;
            Call<void>(e.base + Off::kLoadSavedPacks, e.game, false); // sets the stack only if it is another one
            if (!e.Dirty()) return;
            Log("packs: new selection");
            started = now;
            PackCover::Begin();
            Enter(Phase::Covering);
            break;
        case Phase::Covering: // tasks still running would write into what the reload replaces
            if (!PackCover::Held() || (e.Loading() && inPhase < 5000)) return;
            composing = true;
            Call<void>(e.base + Off::kComposePacks, e.manager);
            composing = false;
            Log("packs: stack composed in %llu ms, dirty=%d", GetTickCount64() - now, e.Dirty());
            Enter(Phase::Loading);
            break;
        case Phase::Loading: // one task's end can queue the next
            calm = e.Loading() ? 0 : calm + 1;
            if (calm < 5 && inPhase < 20000) return;
            Log("packs: loaded after %llu ms%s", now - started, calm < 5 ? " (gave up waiting)" : "");
            SkinWear::Refresh(); // the reload empties the game's list of player models: without this some stay invisible
            if (!RebuildTerrain(e)) return Finish("no level renderer, done");
            Enter(Phase::Meshing);
            break;
        case Phase::Meshing:
        {
            uintptr_t level = 0;
            Meshes m;
            if (!m.Count(e.LevelRenderer(level))) return Finish("no chunks, done");
            calm = !m.busy && m.built && m.built == lastBuilt ? calm + 1 : 0;
            lastBuilt = m.built;
            if ((calm < 12 || inPhase < 100) && inPhase < 6000) return;
            Log("packs: %zu chunk meshes, %zu being built", m.built, m.busy);
            Finish("done");
            break;
        }
        }
    }

    // Minecraft looks for errors in the active packs (the moving bars beside a pack). In a world three pages with packs
    // run at once and each one's check cancels the one before, whose packs then stay at "checking" for good:
    // when nothing is being checked any more, such a page starts its check again.
    void FinishCheck(uintptr_t page)
    {
        static ULONGLONG next = 0;
        const auto now = GetTickCount64();
        if (now < next) return;
        const auto view = Ptr(page, Off::kPackViewSelected), end = Ptr(view, Off::kPackViewItems + 8);
        for (auto at = Ptr(view, Off::kPackViewItems); at && at < end; at += 2 * sizeof(uintptr_t))
        {
            uint8_t state = 0;
            if (!Game::Read(Ptr(at) + Off::kPackItemCheck, state) || state != 1) continue; // 1 = checking, 2 = done
            Engine e;
            if (!e.Find()) return;
            for (unsigned kind : Off::kPackCheckLoads)
                if (!Call<bool>(e.base + Off::kLoadsDone, e.loads, kind)) return;
            *reinterpret_cast<uint8_t*>(page + Off::kPackPageCheck) = 1; // the page's next tick starts it
            next = now + 250;
            return;
        }
    }

    // ResourcePacksScreenController::tick, every frame while a page with packs exists: also the world's own packs.
    int OnTick(void* controller)
    {
        const int dirty = tick(controller);
        if (!active) return dirty;
        FinishCheck(reinterpret_cast<uintptr_t>(controller));
        for (const auto view : {Off::kPackViewSelected, Off::kPackViewAvailable})
        {
            const auto items = Ptr(reinterpret_cast<uintptr_t>(controller), view);
            const auto first = Ptr(items, Off::kPackViewItems);
            if (!first || first == Ptr(items, Off::kPackViewItems + 8)) continue;
            if (const auto source = Ptr(Ptr(first), Off::kPackItemSource); IsGlobalList(source))
            {
                list = source, pageOpen = GetTickCount64();
                break;
            }
        }
        return dirty;
    }

    bool OnInvalid(void* listener)
    {
        const bool ok = invalid(listener);
        return ok || (composing && reinterpret_cast<uintptr_t>(_ReturnAddress()) == Game::Base() + Off::kPackComposeReturn);
    }

    struct Patch { uintptr_t rva; std::vector<uint8_t> game, ours; };
    std::vector<Patch> Patches()
    {
        std::vector<Patch> all;
        for (auto rva : Off::kPackChecks) all.push_back({rva - 2, {0x84, 0xC0}, {0x0C, 0x01}}); // test al,al -> or al,1
        // The window with a pack's own settings asks the same at the end of a function: return true instead.
        static_assert(sizeof Off::kPackOptionsGame == sizeof Off::kPackOptionsOurs);
        all.push_back({Off::kPackOptionsCheck, {std::begin(Off::kPackOptionsGame), std::end(Off::kPackOptionsGame)},
                       {std::begin(Off::kPackOptionsOurs), std::end(Off::kPackOptionsOurs)}});
        return all;
    }
}


void DebugReloadPacks() { reread = true; } // clawz.page "packreload": reads global_resource_packs.json again
#else
void DebugReloadPacks() {}
#endif

namespace
{
    class ResourcePacks final : public Module
    {
    public:
        ResourcePacks() : Module("Resource Packs", "Change packs while playing: Settings > Global Resources, then close Settings.", Category::Render)
        {
#ifdef PACKS_LIVE
            available = false;
            const auto base = Game::Base();
            if (!base) return;
            for (const auto& p : Patches())
                if (memcmp(reinterpret_cast<const void*>(base + p.rva), p.game.data(), p.game.size())) return;
            available = ModuleUtil::Hook(reinterpret_cast<void*>(base + Off::kPackPageTick), OnTick,
                                         reinterpret_cast<void**>(&tick), "ResourcePacksScreenController::tick") &&
                        ModuleUtil::Hook(reinterpret_cast<void*>(base + Off::kPackInvalid), OnInvalid,
                                         reinterpret_cast<void**>(&invalid), "Pack stack invalidation");
            if (available) Game::OnGameThread(Step);
#endif
        }

        void OnEnable() override { Set(true); }
        void OnDisable() override { Set(false); }

    private:
        void Set([[maybe_unused]] bool on)
        {
#ifdef PACKS_LIVE
            if (!available) return;
            active = on;
            for (const auto& p : Patches())
                Modules::WriteBytes(reinterpret_cast<uint8_t*>(Game::Base() + p.rva), on ? p.ours : p.game);
#endif
        }
    };
}

Module* CreateResourcePacks() { return new ResourcePacks(); }
