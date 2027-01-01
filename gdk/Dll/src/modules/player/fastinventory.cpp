// Fast Inventory: the inventory, chests, furnaces and the other container screens open and close at once.
// The game slides and fades them (ui_common.json, container_screen_*_animation_*): animations started by the
// events "screen.entrance_push / _pop" and "screen.exit_push / _pop"; the screen is only gone once its exit
// animations have ended. UIAnimationComponent::_tickUIAnim(component, animation, new animations, seconds) moves
// one on: it adds the seconds to the time played, stops at the duration and says when it is done. Given all the
// time that is left, the animation ends the way the game ends it, on its first step.
// "No ping delay" (openahead.h) opens the player's inventory right after asking the server for it, with the game's own
// handler for the server's answer. Moving items needs no window number, and the server gets the request before anything else.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <utility>
#include "common.h"
#include "ecs.h"
#include "game.h"
#include "offsets.h"
#include "openahead.h"
#include "packethandler.h"
#include "sigs.h"
#include "uitree.h"

namespace
{
    using namespace ModuleUtil;

    std::atomic<bool> s_on = false;

    // The game's id of an event name (FNV-1a).
    constexpr uint32_t EventId(std::string_view name)
    {
        uint32_t h = 0x811C9DC5;
        for (char c : name) h = (h ^ static_cast<uint8_t>(c)) * 0x01000193;
        return h;
    }
    constexpr uint32_t kScreenEvents[] = {EventId("screen.entrance_push"), EventId("screen.entrance_pop"),
                                          EventId("screen.exit_push"), EventId("screen.exit_pop")};

    bool InContainer(uintptr_t control)
    {
        uintptr_t root = control;
        for (int i = 0; i < 64; ++i)
        {
            const uintptr_t up = UiTree::Parent(root);
            if (!up) break;
            root = up;
        }
        return UiTree::IsContainer(UiTree::Name(root));
    }

    using TickAnimFn = int(__fastcall*)(void* component, void* animation, void* added, float seconds);
    TickAnimFn oTickAnim;
    int __fastcall hkTickAnim(void* component, void* animation, void* added, float seconds)
    {
        if (s_on && component && animation)
        {
            const uintptr_t anim = reinterpret_cast<uintptr_t>(animation);
            if (std::ranges::find(kScreenEvents, *reinterpret_cast<uint32_t*>(anim + Off::kAnimPlayEvent)) != std::end(kScreenEvents) &&
                InContainer(*reinterpret_cast<uintptr_t*>(reinterpret_cast<uintptr_t>(component) + Off::kAnimControl)))
            {
                const float left = *reinterpret_cast<float*>(anim + Off::kAnimDuration) - *reinterpret_cast<float*>(anim + Off::kAnimPlayed);
                static std::atomic<bool> logged = false;
                if (!logged.exchange(true)) Log("fastinventory: %.3f s of animation skipped", left);
                seconds = std::max(seconds, left);
            }
        }
        return oTickAnim(component, animation, added, seconds);
    }

    // Packets: 0x30 bytes, then the payload. Interact: action +0, target's runtime id +8. ContainerOpen: window +0, type +1, block +4,
    // entity's unique id +0x10. ContainerClose: window +0, type +1, closed by the server +2.
    constexpr uintptr_t kPayload = 0x30;
    constexpr int kInteract = 0x21, kContainerClose = 0x2F;
    constexpr uint8_t kOpenInventory = 6;
    struct OpenPacket
    {
        uintptr_t vtable = 0; // the handler reads fields only
        int priority = 2, reliability = 1;
        uint8_t base[0x20] = {};
        uint8_t window = 0, type = OpenAhead::kInventory;
        int block[3] = {};
        int64_t entity = -1;
        int unknown = 1; // as the game's server sends it
    };
    static_assert(offsetof(OpenPacket, window) == kPayload && offsetof(OpenPacket, block) == 0x34 && offsetof(OpenPacket, entity) == 0x40);
    struct ClosePacket // copied from the game's
    {
        uint8_t base[kPayload];
        uint8_t window, type, byServer, unused;
        int unknown;
    };
    static_assert(sizeof(ClosePacket) == 0x38);

    using SendFn = void(__fastcall*)(void* sender, void* packet);
    using HandleFn = void(__fastcall*)(void* self, const void* from, void* packet);
    SendFn oSend;
    HandleFn oOpen, oClose;
    void* s_openTarget = nullptr; // what the handler's vtable holds

    // All on the game's thread.
    std::atomic<bool> s_ahead = false;
    OpenAhead s_state;
    uintptr_t s_player = 0; // it belongs to
    ClosePacket s_kept;
    void* s_sender = nullptr; // that s_kept goes to

    int PacketId(void* packet) { return (*reinterpret_cast<int(__fastcall***)(void*)>(packet))[1](packet); }
    bool ContainerShown()
    {
        uintptr_t manager = 0;
        return s_player && Game::Read(s_player + Off::kContainerManager, manager) && manager;
    }
    bool Handle(HandleFn handle, uintptr_t handler, void* packet)
    {
        static const uint8_t from[0xB0] = {}; // NetworkIdentifier: only kept for a chunk that isn't loaded yet
        __try
        {
            handle(reinterpret_cast<void*>(handler), from, packet);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // The key's request for the own inventory; a mount's one goes the usual way.
    bool ForOwnInventory(uintptr_t packet)
    {
        uint8_t action = 0;
        uint64_t target = 0;
        const uintptr_t player = Game::LocalPlayer();
        if (!player || !Game::Read(packet + kPayload, action) || action != kOpenInventory || !Game::Read(packet + kPayload + 8, target)) return false;
        const auto* own = Game::TryGet<Game::RuntimeIDComponent>(player);
        return own && own->id == target;
    }
    void OpenNow()
    {
        Game::Vec3 pos;
        float yaw;
        const uintptr_t handler = PacketHandler(s_openTarget);
        if (!handler || !Game::PlayerPosition(pos, yaw)) return;
        s_player = Game::LocalPlayer();
        s_state.Requested(GetTickCount64());
        OpenPacket open;
        open.block[0] = static_cast<int>(std::floor(pos.x)), open.block[1] = static_cast<int>(std::floor(pos.y - 1.62f)), open.block[2] = static_cast<int>(std::floor(pos.z));
        const bool ok = Handle(oOpen, handler, &open);
        static bool logged = false;
        if (!ok || !std::exchange(logged, true)) Log("fastinventory: opened without the server: %s", !ok ? "failed" : ContainerShown() ? "yes" : "not yet");
    }

    void __fastcall hkSend(void* sender, void* packet)
    {
        const int id = PacketId(packet);
        if (id == kContainerClose && s_player && s_player == Game::LocalPlayer())
        {
            auto* close = static_cast<ClosePacket*>(packet);
            if (s_state.Closed(close->window, GetTickCount64()) != OpenAhead::Do::Pass)
            {
                memcpy(&s_kept, close, sizeof s_kept), s_sender = sender;
                return;
            }
        }
        oSend(sender, packet);
        if (id == kInteract && s_on && s_ahead && ForOwnInventory(reinterpret_cast<uintptr_t>(packet))) OpenNow();
    }
    void __fastcall hkOpen(void* self, const void* from, void* packet)
    {
        auto* p = static_cast<uint8_t*>(packet);
        if (s_player && s_player == Game::LocalPlayer())
        {
            const auto what = s_state.Opened(p[kPayload + 1], p[kPayload], ContainerShown(), GetTickCount64());
            if (what == OpenAhead::Do::DropAndClose) s_kept.window = s_state.Window(), oSend(s_sender, &s_kept);
            if (what != OpenAhead::Do::Pass)
            {
                p[0x11] = 1; // handled, as the handler marks it
                return;
            }
        }
        oOpen(self, from, packet);
    }
    void __fastcall hkClose(void* self, const void* from, void* packet)
    {
        s_state.ServerClosed(!static_cast<ClosePacket*>(packet)->byServer);
        oClose(self, from, packet);
    }
    void Frame()
    {
        if (!s_player) return;
        if (s_player != Game::LocalPlayer()) // another world
        {
            s_state = {}, s_player = 0;
            return;
        }
        // With a container open the game would report the confirmation as an error.
        if (ContainerShown() || !s_state.GiveUp(GetTickCount64())) return;
        ClosePacket confirm{};
        confirm.type = 0xF7; // none
        const uintptr_t handler = PacketHandler(s_openTarget);
        Log("fastinventory: the server didn't confirm the close, %s", handler && Handle(oClose, handler, &confirm) ? "going on" : "failed");
    }
    bool InstallAhead()
    {
#ifdef CLAWZ_HOST
        return true; // no game there: the page only
#endif
        s_openTarget = Sigs::Resolve(Sigs::HandleContainerOpen);
        void *close = Sigs::Resolve(Sigs::HandleContainerClose), *send = Sigs::Resolve(Sigs::SendToServer);
        if (!s_openTarget || !close || !send) return false;
        if (!Hook(close, &hkClose, reinterpret_cast<void**>(&oClose), "handle(ContainerClosePacket)") ||
            !Hook(s_openTarget, &hkOpen, reinterpret_cast<void**>(&oOpen), "handle(ContainerOpenPacket)") ||
            !Hook(send, &hkSend, reinterpret_cast<void**>(&oSend), "LoopbackPacketSender::sendToServer"))
            return false;
        Game::OnGameThread(&Frame);
        return true;
    }

    class FastInventory : public Module
    {
    public:
        FastInventory() : Module("Fast Inventory", "Inventory and chests open and close at once, without sliding", Category::Player)
        {
            settings.push_back(Setting::MakeToggle("No ping delay", false).Desc("Opens instantly, even with high ping"));
        }
        void OnEnable() override { s_on = true; }
        void OnDisable() override { s_on = false; }
        void OnFrame() override { s_ahead = m_aheadWorks && settings[0].on; }
        bool SettingVisible(int) const override { return m_aheadWorks; }
        bool m_aheadWorks = false;
    };
}

Module* CreateFastInventory()
{
    auto* m = new FastInventory();
    m->available = Hook(Sigs::Resolve(Sigs::TickUiAnim), &hkTickAnim, reinterpret_cast<void**>(&oTickAnim), "UIAnimationComponent::_tickUIAnim");
    m->m_aheadWorks = InstallAhead();
    return m;
}
