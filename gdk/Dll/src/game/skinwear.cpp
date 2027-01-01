#include "skinwear.h"
#include "common.h"
#include "ecs.h"
#include "game.h"
#include "offsets.h"
#include "packethandler.h"
#include "paths.h"
#include "sigs.h"
#include "skinmodel.h"
#include "world.h"
#include <algorithm>
#include <memory>
#include <mutex>

namespace
{
    using Skin = std::shared_ptr<void>; // SerializedSkinRef = std::shared_ptr<ThreadOwner<SerializedSkinImpl>>

    // Packet = 0x30 bytes, then PlayerSkinPacketPayload: UUID +0, skin +0x10, new and old name +0x20 / +0x40; 0x98 in all.
    constexpr uintptr_t kPacketUuid = 0x30, kPacketSkin = 0x40;
    constexpr int kSendToServer = 2; // PacketSender

    using CtorFn = void*(__fastcall*)(void* packet);
    using HandleFn = void(__fastcall*)(void* self, const void* from, void* packet);
    using SendFn = void(__fastcall*)(void* sender, void* packet);
    CtorFn s_ctor = nullptr;
    HandleFn s_handle = nullptr;
    using UpdateFn = void(__fastcall*)(void* player, const Skin& skin, int clientSubId);
    UpdateFn s_update = nullptr;

    // ConnectionSkinInfo: what the login is written from.
    struct LoginSkin
    {
        uintptr_t id, image, capeId, cape; // const std::string&, const mce::Image&, ...
        const Skin* skin;
    };
    using LoginFn = void(__fastcall*)(void* json, const LoginSkin* skin);
    LoginFn oLogin = nullptr;

    std::mutex s_mutex; // everything below
    Skin s_worn, s_own; // s_own: kept from before the first one was put on
    std::string s_name, s_wantName;
    uintptr_t s_want = 0;
    constexpr uintptr_t kDefault = 1, kDumpLogin = 2, kWho = 3, kView = 4; // instead of a skin: the packet's default one, tests
    bool s_wanted = false;
    uintptr_t s_loginImpl = 0; // the worn skin the last login carried
    std::atomic<uintptr_t> s_wornImpl = 0;
    std::atomic<bool> s_any = false;
    std::atomic<int> s_result = 0;

    LoginSkin ForLogin(const Skin& skin)
    {
        const uintptr_t impl = reinterpret_cast<uintptr_t>(skin.get()), cape = impl + Off::kSkinAnimated - 0x30;
        return {impl, cape - 0x30, impl + Off::kSkinAnimated + 0x78, cape, &skin};
    }

    void __fastcall hkLogin(void* json, const LoginSkin* own)
    {
        Skin worn;
        {
            std::lock_guard lock(s_mutex);
            worn = s_worn;
            s_loginImpl = reinterpret_cast<uintptr_t>(worn.get());
        }
        if (!worn) return oLogin(json, own);
        const LoginSkin skin = ForLogin(worn);
        oLogin(json, &skin);
        Log("skinwear: the login carries the worn skin");
    }

    uintptr_t Handler() { return PacketHandler(reinterpret_cast<void*>(s_handle)); }

    uintptr_t Sender()
    {
        uintptr_t sender = 0;
        const uintptr_t client = Game::ClientInstance();
        return client && Game::Read(client + Off::kPacketSender, sender) ? sender : 0;
    }

    bool Uuid(uintptr_t player, uint64_t uuid[2])
    {
        __try
        {
            const auto* c = Game::TryGet<Game::UserEntityIdentifierComponent>(player);
            if (c) uuid[0] = c->uuid[0], uuid[1] = c->uuid[1];
            return c && (uuid[0] || uuid[1]);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }
    bool UniqueId(uintptr_t actor, int64_t& id)
    {
        __try
        {
            const auto* c = Game::TryGet<Game::ActorUniqueIDComponent>(actor);
            if (c) id = c->id;
            return c != nullptr;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }
    // The own id. `listed`: the player list has it for this entity; servers (The Hive) may leave the player out of the list or
    // list them as somebody else, and the packet handler only changes who is in it.
    bool OwnUuid(uint64_t uuid[2], bool& listed)
    {
        listed = false;
        const uintptr_t player = Game::LocalPlayer();
        if (!player || !Uuid(player, uuid)) return false;
        static std::vector<Game::ListedPlayer> list(512);
        int64_t id = 0;
        const bool known = UniqueId(player, id);
        const int n = Game::PlayerList(list.data(), 512);
        for (int i = 0; i < n && !listed; ++i) listed = known && !memcmp(list[i].uuid, uuid, 16) && list[i].actorId == id;
        return true;
    }

    // A reference of our own to a skin the game holds. Only on the game's thread, where nobody takes it away meanwhile.
    Skin Take(uintptr_t impl)
    {
        const auto copy = [&](uintptr_t ref) -> Skin {
            uintptr_t at = 0;
            return ref && Game::Read(ref, at) && at == impl ? *reinterpret_cast<const Skin*>(ref) : Skin();
        };
        static std::vector<Game::ListedPlayer> listed(512);
        const int n = Game::PlayerList(listed.data(), 512);
        for (int i = 0; i < n; ++i)
            if (Skin s = copy(listed[i].skinRef)) return s;
        uintptr_t players[256];
        const int m = World::Players(players, 256);
        for (int i = 0; i < m; ++i)
            if (uintptr_t ref = 0; Game::Read(players[i] + Off::kSkin, ref))
                if (Skin s = copy(ref)) return s;
        uintptr_t own = 0;
        return Game::LocalPlayer() && Game::Read(Game::LocalPlayer() + Off::kSkin, own) ? copy(own) : Skin();
    }

    // `player`: not in the player list, so changed directly.
    bool Guarded(void* packet, uintptr_t sender, uintptr_t handler, uintptr_t player, const Skin& skin)
    {
        __try
        {
            if (sender) (*reinterpret_cast<SendFn**>(sender))[kSendToServer](reinterpret_cast<void*>(sender), packet);
            static const uint8_t from[0xB0] = {}; // NetworkIdentifier: this handler doesn't look at it
            s_handle(reinterpret_cast<void*>(handler), from, packet);
            if (player) s_update(reinterpret_cast<void*>(player), skin, 0);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }
    // `server`: also tell the server, else only the own view.
    bool Apply(const Skin& skin, bool server)
    {
        uint64_t uuid[2];
        const uintptr_t handler = Handler(), sender = Sender();
        bool listed;
        const bool known = OwnUuid(uuid, listed);
        if (!skin || !handler || !sender || !known)
        {
            Log("skinwear: can't: skin %d handler %d sender %d id %d", skin != nullptr, handler != 0, sender != 0, known);
            return false;
        }
        alignas(16) uint8_t packet[0x100] = {};
        s_ctor(packet);
        memcpy(packet + kPacketUuid, uuid, 16);
        Skin& in = *reinterpret_cast<Skin*>(packet + kPacketSkin); // the constructor's empty one goes
        in = skin;
        const bool ok = Guarded(packet, server ? sender : 0, handler, listed ? 0 : Game::LocalPlayer(), skin);
        in.reset(); // the names are empty: nothing else to free
        Log("skinwear: %s, %s -> %s", server ? "sent to the server" : "own view only", listed ? "listed" : "not in the player list", ok ? "ok" : "FAILED");
        return ok;
    }

    // Players whose model is built again (Refresh), nearby ones first. A few per frame: a server can list hundreds.
    struct Id { uint64_t uuid[2]; };
    std::vector<Id> s_refresh; // game's thread only
    size_t s_refreshed = 0;
    void RefreshSome()
    {
        if (s_refresh.empty()) return;
        static std::vector<Game::ListedPlayer> list(512);
        const int n = Game::PlayerList(list.data(), 512);
        const uintptr_t handler = Handler();
        for (int left = 4; left && handler && !s_refresh.empty(); --left)
        {
            const Id id = s_refresh.back();
            s_refresh.pop_back();
            for (int i = 0; i < n; ++i)
            {
                if (memcmp(list[i].uuid, id.uuid, 16) || !list[i].skinImpl) continue;
                const Skin skin = *reinterpret_cast<const Skin*>(list[i].skinRef);
                alignas(16) uint8_t packet[0x100] = {};
                s_ctor(packet);
                memcpy(packet + kPacketUuid, id.uuid, 16);
                Skin& in = *reinterpret_cast<Skin*>(packet + kPacketSkin);
                in = skin;
                s_refreshed += Guarded(packet, 0, handler, 0, skin);
                in.reset();
                break;
            }
        }
        if (!handler) s_refresh.clear();
        if (s_refresh.empty()) Log("skinwear: %zu player models built again", s_refreshed);
    }

#ifdef CLAWZ_DEV
    bool FillGuarded(void* json, const LoginSkin* skin)
    {
        __try
        {
            hkLogin(json, skin); // the way a login goes
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }
    void DumpLoginNow()
    {
        const Skin own = Take(Game::LocalSkin());
        if (!own) return Log("skinwear: login test: no skin");
        const LoginSkin skin = ForLogin(own);
        alignas(16) static uintptr_t json[2] = {}; // Json::Value, null; never freed
        const bool worn = s_wornImpl != 0, ok = FillGuarded(json, &skin);
        const std::string text = Game::JsonText(reinterpret_cast<uintptr_t>(json));
        FILE* f = nullptr;
        if (!_wfopen_s(&f, (Paths::DirW() + (worn ? L"skin-login-worn.json" : L"skin-login-own.json")).c_str(), L"wb") && f) fwrite(text.data(), 1, text.size(), f), fclose(f);
        Log("skinwear: login test (%s): %s, %zu bytes", worn ? "worn" : "own", ok ? "ok" : "FAILED", text.size());
        json[0] = json[1] = 0;
    }
#endif

    // Every frame on the game's thread.
    void Frame()
    {
        static uintptr_t s_player = 0;
        static ULONGLONG s_again = 0; // when to put it on again in a new world
        static int s_tries = 0;       // left: the player list can take a while
        const uintptr_t player = Game::LocalPlayer();
        if (player != s_player)
        {
            s_player = player;
            s_refresh.clear();
            s_again = player && s_wornImpl ? GetTickCount64() + 1500 : 0, s_tries = 15;
        }
        if (!player) return;
        if (s_again && GetTickCount64() >= s_again)
        {
            s_again = 0;
            Skin worn;
            bool carried;
            {
                std::lock_guard lock(s_mutex);
                worn = s_worn, carried = worn && s_loginImpl == reinterpret_cast<uintptr_t>(worn.get());
            }
            if (worn && !Apply(worn, !carried) && --s_tries > 0) s_again = GetTickCount64() + 1000;
        }
        RefreshSome();
        if (!s_any.exchange(false)) return;
        uintptr_t want;
        std::string name;
        Skin own;
        {
            std::lock_guard lock(s_mutex);
            if (!std::exchange(s_wanted, false)) return;
            want = s_want, name = s_wantName, own = s_own;
        }
#ifdef CLAWZ_DEV
        if (want == kDumpLogin) return DumpLoginNow();
        if (want == kView) // the default skin and back, only in the own view: nothing reaches the server
        {
            static Skin before;
            if (Skin back = std::exchange(before, {})) return void(Apply(back, false));
            alignas(16) uint8_t packet[0x100] = {};
            s_ctor(packet);
            before = Take(Game::LocalSkin());
            if (before) Apply(std::move(*reinterpret_cast<Skin*>(packet + kPacketSkin)), false);
            return;
        }
        if (want == kWho)
        {
            uint64_t uuid[2];
            bool listed;
            const bool known = OwnUuid(uuid, listed);
            const uintptr_t mine = Game::LocalSkin();
            return Log("skinwear: own id %d, listed %d, own skin %d, handler %d, sender %d", known, listed, mine && Take(mine), Handler() != 0, Sender() != 0);
        }
#endif
        if (!want) // the own one
        {
            const bool ok = !own || Apply(own, true);
            std::lock_guard lock(s_mutex);
            s_worn.reset(), s_own.reset(), s_name.clear(), s_wornImpl = 0, s_result = ok ? 1 : -1; // a login has the own one in any case
            return;
        }
        Skin skin;
        if (want == kDefault)
        {
            alignas(16) static uint8_t packet[0x100] = {};
            s_ctor(packet);
            skin = std::move(*reinterpret_cast<Skin*>(packet + kPacketSkin));
        }
        else skin = Take(want);
        if (!own)
            if (const uintptr_t mine = Game::LocalSkin()) own = Take(mine);
        const bool ok = own && Apply(skin, true);
        std::lock_guard lock(s_mutex);
        if (ok) s_worn = skin, s_own = own, s_name = name, s_wornImpl = reinterpret_cast<uintptr_t>(skin.get());
        s_result = ok ? 1 : -1;
    }

    void Queue(uintptr_t impl, const std::string& name)
    {
        std::lock_guard lock(s_mutex);
        s_want = impl, s_wantName = name, s_wanted = true;
        s_any = true;
    }
}

namespace SkinWear
{
#ifdef CLAWZ_HOST // no game to wear it in: the page only
    bool Install() { return true; }
    void Wear(uintptr_t impl, const std::string& name) { s_wornImpl = impl, s_name = name, s_result = 1, Log("skinwear: wear \"%s\"", name.c_str()); }
    void Restore() { s_wornImpl = 0, s_result = 1, Log("skinwear: own skin"); }
    void Refresh() {}
#else
    bool Install()
    {
        s_ctor = reinterpret_cast<CtorFn>(Sigs::Resolve(Sigs::PlayerSkinPacketCtor));
        s_handle = reinterpret_cast<HandleFn>(Sigs::Resolve(Sigs::HandlePlayerSkin));
        const bool login = ModuleUtil::Hook(Sigs::Resolve(Sigs::FillPersonaJson), &hkLogin, reinterpret_cast<void**>(&oLogin), "BaseConnectionRequest::_fillPersonaJson");
        s_update = reinterpret_cast<UpdateFn>(Sigs::Resolve(Sigs::PlayerUpdateSkin));
        if (!s_ctor || !s_handle || !s_update || !login) return false;
        Game::OnGameThread(&Frame);
        return true;
    }
    void Wear(uintptr_t impl, const std::string& name) { Queue(impl, name); }
    void Restore()
    {
        if (Worn()) Queue(0, {});
    }
    void Refresh()
    {
        const uintptr_t self = Game::LocalPlayer();
        if (!s_ctor || !s_handle || !s_update || !self) return;
        s_refresh.clear(), s_refreshed = 0;
        static std::vector<Game::ListedPlayer> list(512);
        const int n = Game::PlayerList(list.data(), 512);
        for (int i = 0; i < n; ++i)
            if (list[i].skinImpl) s_refresh.push_back({{list[i].uuid[0], list[i].uuid[1]}});
        uintptr_t near_[256]; // taken from the back: those in sight, the own player first of all
        int m = World::Players(near_, 255);
        near_[m++] = self;
        for (int i = 0; i < m; ++i)
        {
            Id id;
            if (!Uuid(near_[i], id.uuid)) continue;
            const auto at = std::find_if(s_refresh.begin(), s_refresh.end(), [&](const Id& r) { return !memcmp(r.uuid, id.uuid, 16); });
            if (at != s_refresh.end()) std::rotate(at, at + 1, s_refresh.end());
        }
        // Not every server lists the player themselves: then directly, as in Apply.
        uint64_t own[2];
        bool listed = false;
        if (OwnUuid(own, listed) && !listed)
            if (const Skin skin = Take(Game::LocalSkin())) Apply(skin, false);
    }
#endif
    bool Worn() { return s_wornImpl != 0; }
    uintptr_t WornSkin() { return s_wornImpl; }
    std::string WornName()
    {
        std::lock_guard lock(s_mutex);
        return s_name;
    }
    bool ReadWorn(const std::function<bool(uintptr_t impl)>& read)
    {
        std::lock_guard lock(s_mutex); // so it isn't let go of meanwhile
        return s_wornImpl && read(s_wornImpl);
    }
    void WearDefault() { Wear(kDefault, "Default"); }
    void DumpLogin() { Wear(kDumpLogin, {}); }
    void LogOwn() { Wear(kWho, {}); }
    void TestView() { Wear(kView, {}); }
    int TakeResult() { return s_result.exchange(0); }
}
