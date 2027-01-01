// Close Recipe Book: the inventory, crafting table and furnaces open without the recipe book.
// The player object keeps how each of them opens. After joining that is "not chosen yet", which the game takes as open.
// While none of them is on screen it is set to "closed", so a book opened by hand is closed again the next time.
#include "common.h"
#include "ecs.h"
#include "offsets.h"

namespace
{
    enum Layout { kNotChosen, kClosed, kOpen, kCreativeList };
    struct Kept
    {
        uintptr_t offset;
        bool creative; // has the creative item list, which stays
        int own = -1;  // the player's own value while ours is in place
    };
    Kept s_kept[] = {{Off::kInventoryLayout, true}, {Off::kCraftingLayout, true}, {Off::kFurnaceLayout, false}};
    uintptr_t s_player = 0;
    std::atomic<bool> s_on{false};

    int DefaultGameType(uintptr_t player)
    {
        __try
        {
            const uintptr_t level = *reinterpret_cast<uintptr_t*>(player + Off::kPlayerLevel);
            return (*reinterpret_cast<int(__fastcall***)(uintptr_t)>(level))[Off::kDefaultGameType / 8](level);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    }
    // As the game decides it. Not known = creative, so the item list never gets lost.
    bool Creative(uintptr_t player)
    {
        const auto* mode = Game::TryGet<Game::ActorGameTypeComponent>(player);
        if (!mode) return true;
        int type = mode->type;
        if (type == 5) type = DefaultGameType(player);
        return type == 1 || type == -1;
    }

    void Frame() // on the game's thread
    {
        const uintptr_t player = Game::LocalPlayer();
        if (player != s_player)
        {
            s_player = player;
            for (Kept& k : s_kept) k.own = -1;
        }
        uintptr_t container = 0;
        if (!player || !Game::Read(player + Off::kContainerManager, container) || container) return;
        const bool on = s_on;
        if (!on && std::all_of(std::begin(s_kept), std::end(s_kept), [](const Kept& k) { return k.own < 0; })) return;
        const bool creative = Creative(player);
        for (Kept& k : s_kept)
        {
            int now = 0;
            if (!Game::Read(player + k.offset, now)) continue;
            int want = now;
            if (on && !(k.creative && creative))
            {
                if (now == kNotChosen || now == kOpen) k.own = now, want = kClosed;
            }
            else if (k.own >= 0)
            {
                if (now == kClosed) want = k.own;
                k.own = -1;
            }
            if (want != now) Game::Write(player + k.offset, want);
        }
    }

    class CloseRecipeBook : public Module
    {
    public:
        CloseRecipeBook() : Module("Close Recipe Book", "Your inventory opens without the recipe book. You can still open it", Category::Player) {}
        void OnEnable() override { s_on = true; }
        void OnDisable() override { s_on = false; }
    };
}

Module* CreateCloseRecipeBook()
{
    Game::OnGameThread(&Frame);
    return new CloseRecipeBook();
}
