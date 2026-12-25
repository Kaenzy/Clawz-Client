// Ping: average round trip to the server from RakNet's RemoteSystemStruct, packet loss from its statistics.
// Server Info: address, players, ping and session time on one HUD pill (same connection lookup).
#include "common.h"
#include "serverlist.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Ping
    // RakNet (1.1.5.0): the game calls RakPeer::Receive (vtable[23]) every tick; the hook remembers the
    // peers. RakPeer: active connections = RemoteSystemStruct*[] at +0x250, count +0x258.
    // RemoteSystemStruct: isActive +0, weInitiatedTheConnection +0x25E8, ping samples (u16, 0xFFFF =
    // unused) at +0x25F0 step 0x10 x5, connectMode +0x268C (7 = connected). Same math as GetAveragePing.
    using ReceiveFn = void*(__fastcall*)(void*);
    ReceiveFn oReceive;
    void* s_rakPeerVTable;
    std::atomic<void*> s_peers[4];

    void* __fastcall hkReceive(void* peer)
    {
        for (auto& slot : s_peers)
        {
            void* expected = nullptr;
            if (slot.load() == peer || slot.compare_exchange_strong(expected, peer)) break;
        }
        return oReceive(peer);
    }

    // ReliabilityLayer::GetStatistics (RemoteSystemStruct + 3000) fills RakNetStatistics;
    // packetlossLastSecond (float, resent / (sent + resent) bytes) is at +0xD8.
    using StatsFn = void*(__fastcall*)(void* reliabilityLayer, void* out);
    StatsFn s_getStats;

    bool PacketLoss(uintptr_t connection, float& loss)
    {
        alignas(16) uint8_t stats[0x100];
        __try
        {
            s_getStats(reinterpret_cast<void*>(connection + 3000), stats);
            memcpy(&loss, stats + 0xD8, sizeof loss);
            return loss >= 0.f && loss <= 1.f;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // Average round trip (ms) to the server we connected to; -1 when not on a server (a hosted world's
    // incoming players are skipped: we did not initiate those connections). `connection` = its
    // RemoteSystemStruct.
    int ServerPing(uintptr_t* connection = nullptr)
    {
        for (auto& slot : s_peers)
        {
            const uintptr_t peer = reinterpret_cast<uintptr_t>(slot.load());
            void* vtable = nullptr;
            uintptr_t list = 0;
            uint32_t count = 0;
            if (!peer || !Game::Read(peer, vtable) || vtable != s_rakPeerVTable || !Game::Read(peer + 0x250, list) ||
                !Game::Read(peer + 0x258, count) || !list || count > 64)
                continue;
            for (uint32_t i = 0; i < count; ++i)
            {
                uintptr_t rs = 0;
                uint8_t active = 0, initiated = 0;
                int mode = 0;
                if (!Game::Read(list + i * 8, rs) || !rs || !Game::Read(rs, active) || !Game::Read(rs + 0x268C, mode) ||
                    !Game::Read(rs + 0x25E8, initiated) || !active || mode != 7 || !initiated)
                    continue;
                int sum = 0, samples = 0;
                for (; samples < 5; ++samples)
                {
                    uint16_t t = 0xFFFF;
                    if (!Game::Read(rs + 0x25F0 + samples * 0x10, t) || t == 0xFFFF) break;
                    sum += t;
                }
                if (samples > 0)
                {
                    if (connection) *connection = rs;
                    return sum / samples;
                }
            }
        }
        return -1;
    }

    // RemoteSystemStruct +8 = SystemAddress (sockaddr_in / sockaddr_in6, port in network order).
    std::string ServerAddress(uintptr_t rs)
    {
        uint8_t a[28] = {};
        if (!Game::Read(reinterpret_cast<const void*>(rs + 8), a, sizeof a)) return "";
        const uint16_t family = static_cast<uint16_t>(a[0] | a[1] << 8), port = static_cast<uint16_t>(a[2] << 8 | a[3]);
        char s[64];
        if (family == 2) snprintf(s, sizeof s, "%u.%u.%u.%u:%u", a[4], a[5], a[6], a[7], port);
        else if (family == 23)
        {
            const uint8_t* ip = a + 8; // sin6_addr
            snprintf(s, sizeof s, "[%x:%x:%x:...:%x]:%u", ip[0] << 8 | ip[1], ip[2] << 8 | ip[3], ip[4] << 8 | ip[5], ip[14] << 8 | ip[15], port);
        }
        else return "";
        return s;
    }

    // Players in the local player's level (Entity +0x58 = Level, players vector at Level +0x30).
    int PlayerCount()
    {
        const uintptr_t me = Game::LocalPlayer();
        uintptr_t level = 0, begin = 0, end = 0;
        if (!me || !Game::Read(me + 0x58, level) || !level || !Game::Read(level + 0x30, begin) || !Game::Read(level + 0x38, end) || end < begin)
            return -1;
        const size_t n = (end - begin) / 8;
        return n <= 1000 ? static_cast<int>(n) : -1;
    }

    class ServerInfo : public PillHud
    {
    public:
        enum { kAddress, kFormat, kHideAddress, kPlayers, kPing, kTime };
        ServerInfo() : PillHud("Server Info", "Server address, players online, ping and how long you've been on", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Show address", true));
            settings.push_back(Setting::MakeChoice("Show address as", 0, {"Server name", "Address", "IP"})
                                   .Under(kAddress)
                                   .Descs({"The name from your server list, e.g. \"Hive\" (IP when it's not in the list)",
                                           "The address you typed, e.g. play.example.net (IP when it's not in the list)",
                                           "The server's IP address and port"}));
            settings.push_back(Setting::MakeToggle("Hide numbers (streaming)", false).Under(kAddress).Desc("Never shows the IP"));
            settings.push_back(Setting::MakeToggle("Show players", true));
            settings.push_back(Setting::MakeToggle("Show ping", true));
            settings.push_back(Setting::MakeToggle("Show session time", true));
            AddStyle();
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const ULONGLONG now = GetTickCount64();
            if (now - lastPoll >= 500)
            {
                lastPoll = now;
                uintptr_t rs = 0;
                ping = ServerPing(&rs);
                const std::string addr = ping >= 0 ? ServerAddress(rs) : "";
                if (addr != address) address = addr, since = now, savedName.clear(), savedHost.clear(); // new server: session restarts
                if (addr != loggedAddress && !addr.empty()) loggedAddress = addr, Log("serverinfo: connected to %s", addr.c_str());
                if (!address.empty() && S(kFormat).choice != 2 && savedHost.empty()) ServerList::Lookup(address, savedName, savedHost);
                players = PlayerCount();
            }
            const bool online = ping >= 0;
            if (!online && !preview) return {0, 0};
            std::string v;
            auto add = [&](const std::string& part) {
                if (!part.empty()) v += (v.empty() ? "" : "  ·  ") + part;
            };
            if (S(kAddress).on)
            {
                // Server name / typed address from the saved list when it matches, else the IP.
                const int format = S(kFormat).choice;
                const bool saved = online ? !savedHost.empty() : format != 2;
                std::string a = !online ? (format == 0 ? "Example Server" : format == 1 ? "play.example.net" : "203.0.113.7:19132")
                                : saved && format == 0 && !savedName.empty() ? savedName
                                : saved && format != 2                        ? savedHost
                                                                              : address;
                if (S(kHideAddress).on && (format == 2 || !saved)) a = "hidden";
                add(a.empty() ? "connected" : a);
            }
            if (S(kPlayers).on && (players >= 0 || !online)) add(std::to_string(online ? players : 12) + (players == 1 && online ? " player" : " players"));
            if (S(kPing).on) add(std::to_string(online ? ping : 42) + " ms");
            if (S(kTime).on)
            {
                const ULONGLONG s = online ? (now - since) / 1000 : 754;
                char t[24];
                if (s >= 3600) snprintf(t, sizeof t, "%llu:%02llu:%02llu", s / 3600, s / 60 % 60, s % 60);
                else snprintf(t, sizeof t, "%llu:%02llu", s / 60, s % 60);
                add(t);
            }
            if (v.empty()) v = online ? "online" : "play.example.net";
            return Pill(dl, pos, "SERVER", v.c_str());
        }

    private:
        ULONGLONG lastPoll = 0, since = 0;
        std::string address, savedName, savedHost, loggedAddress; // savedName/Host: the matching saved server
        int ping = -1, players = -1;
    };

    class PingDisplay : public PillHud
    {
    public:
        enum { kLoss, kLossAlways, kColorBy, kGood, kOk };
        PingDisplay() : PillHud("Ping", "Your ping to the server in ms (multiplayer only)", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Show packet loss", true));
            settings.push_back(Setting::MakeToggle("Only when losing packets", false).Under(kLoss).Desc("Hides \"0% loss\" on a clean connection"));
            settings.push_back(Setting::MakeToggle("Color by ping", false).Desc("Green, yellow or red by how good the connection is"));
            settings.push_back(Setting::MakeSlider("Good below", 80.f, 20.f, 200.f, "%.0f ms").Under(kColorBy).In("COLORS", "Green below"));
            settings.push_back(Setting::MakeSlider("Okay below", 150.f, 50.f, 400.f, "%.0f ms").Under(kColorBy).In("COLORS", "Yellow below"));
            AddStyle();
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const ULONGLONG now = GetTickCount64();
            if (now - lastPoll >= 250)
            {
                lastPoll = now;
                uintptr_t connection = 0;
                const int ms = ServerPing(&connection);
                if (ms >= 0 && ping < 0) Log("ping: server connection found (%d ms)", ms);
                ping = ms;
                // Loss covers the last second: refresh it once a second.
                if (ms < 0 || !s_getStats) loss = -1.f;
                else if (now - lastLoss >= 1000)
                {
                    lastLoss = now;
                    float l;
                    loss = PacketLoss(connection, l) ? l : -1.f;
                }
            }
            if (ping < 0 && !preview) return {0, 0}; // single player: nothing to show
            char v[40];
            const int ms = ping >= 0 ? ping : 42;
            const float l = ping >= 0 ? loss : 0.f;
            const bool showLoss = S(kLoss).on && l >= 0.f && (!S(kLossAlways).on || l * 100.f >= 0.5f);
            if (showLoss) snprintf(v, sizeof v, "%d ms  ·  %.0f%% loss", ms, l * 100.f);
            else snprintf(v, sizeof v, "%d ms", ms);
            const ImU32 color = S(kColorBy).on ? RatingColor(ms < S(kGood).value ? 0 : ms < S(kOk).value ? 1 : 2) : 0;
            return Pill(dl, pos, "PING", v, color);
        }

    private:
        ULONGLONG lastPoll = 0, lastLoss = 0;
        int ping = -1;
        float loss = -1.f;
    };
}

Module* CreatePing()
{
    auto* ping = new PingDisplay();
    s_getStats = reinterpret_cast<StatsFn>(Modules::FindPattern(
        "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ?? ?? ?? ?? 48 8B 87 18 19 00 00 4C 8D 87 08"));
    Log("ping: ReliabilityLayer::GetStatistics %p", s_getStats);
    if (void** rakPeer = Game::FindVTable(".?AVRakPeer@RakNet@@"))
    {
        s_rakPeerVTable = rakPeer;
        ping->available = Hook(rakPeer[23], &hkReceive, reinterpret_cast<void**>(&oReceive), "RakPeer::Receive");
    }
    else ping->available = false;
    return ping;
}

Module* CreateServerInfo()
{
    auto* m = new ServerInfo();
    m->available = s_rakPeerVTable != nullptr; // CreatePing (before it) installed the Receive hook
    return m;
}

// For other modules (Tab List): ping to the server (-1 = not on one) and its name from the saved
// server list ("" when not saved: the raw IP is never handed out).
namespace ServerStatus
{
    int Ping() { return ServerPing(); }
    std::string Name()
    {
        uintptr_t rs = 0;
        if (ServerPing(&rs) < 0) return "";
        std::string name, host;
        if (!ServerList::Lookup(ServerAddress(rs), name, host)) return "";
        return !name.empty() ? name : host;
    }
}
