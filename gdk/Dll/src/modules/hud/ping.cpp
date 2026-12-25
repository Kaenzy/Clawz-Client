// Ping: read from the game's own connection objects, for both kinds of connection. ClientNetworkSystem's
// NetworkSystem (+0x20) keeps its NetworkConnections in a vector at +0xA0; NetworkConnection +0x118 is the outermost
// NetworkPeer (batching, compression, encryption, ...), each wrapping the next one at +8. The innermost is either
//   WebRTCNetworkPeer (NetherNet)  NetworkPeer::NetworkStatus +0x58: ping +8, average +0x10, loss +0x1C, average loss
//                                  +0x20 (0..1), refreshed by its update(), which stores half the transport's round trip
//   RakNetNetworkPeer              last ping +0x10C, average +0x110, peer +0x18. Loss: RakPeer::GetStatistics, bytes
//                                  sent / resent in the last second (+8 / +0x10), as its own getNetworkStatus does.
// Server Info: address, players, ping and session time on one HUD pill. The address comes from the active
// connector's GameConnectionInfo (offsets of 1.26.51, see offsets.h): ClientInstance +0x1D0 PacketSender -> +0x20 NetworkSystem -> +0xF8
// RemoteConnectorComposite (+0x68 NetherNet, +0x70 RakNet; +0x50 / +0x60 session owner picks one) ->
// vtable[3] getConnectedGameInfo: host IP std::string +8, typed address +0x28, port +0x8C, featured
// server name +0xD0 + 0x60. Saved names: minecraftpe\external_servers.txt (index:name:host:port).
#include "hudstyle.h"
#include "sigs.h"
#include "world.h"
#include <fstream>
#include <filesystem>

namespace
{
    using namespace ModuleUtil;

    // Vtables of the innermost peers (the game has no RTTI for them); checked by tools/verify.py.
    using namespace Off;

#if CLAWZ_RAKNET
    std::atomic<float> s_rakLoss = -1.f;
    std::atomic<ULONGLONG> s_rakLossTime = 0;
    using GetStatisticsFn = bool(__fastcall*)(void* peer, unsigned index, void* out);
    GetStatisticsFn s_getStatistics;

    // The network thread asks for the ping itself all the time: a safe place to read RakNet's statistics once a second.
    using GetAveragePingFn = int(__fastcall*)(void* peer, void* addressOrGuid);
    GetAveragePingFn oGetAveragePing;
    int __fastcall hkGetAveragePing(void* peer, void* addressOrGuid)
    {
        const int ms = oGetAveragePing(peer, addressOrGuid);
        const ULONGLONG now = GetTickCount64();
        if (ms >= 0 && s_getStatistics && now - s_rakLossTime >= 1000)
        {
            s_rakLossTime = now;
            alignas(16) uint8_t stats[0x100] = {};
            uint64_t sent = 0, resent = 0;
            if (s_getStatistics(peer, 0, stats)) memcpy(&sent, stats + 8, 8), memcpy(&resent, stats + 0x10, 8);
            s_rakLoss = sent + resent ? static_cast<float>(double(resent) / double(sent + resent)) : 0.f;
        }
        return ms;
    }
#endif

    struct Link
    {
        int ping = -1, average = -1; // ms, -1 = not on a server
        float loss = -1.f;           // 0..1, -1 = unknown
    };

    uintptr_t NetworkSystem() // the client's (ClientNetworkSystem)
    {
        const uintptr_t ci = Game::ClientInstance();
        uintptr_t sender = 0, network = 0;
        if (!ci || !Game::Read(ci + kPacketSender, sender) || !sender || !Game::Read(sender + 0x20, network)) return 0;
        return network;
    }

    Link ReadLink()
    {
        Link link;
        const uintptr_t network = NetworkSystem();
        uintptr_t begin = 0, end = 0, connection = 0, peer = 0;
        if (!network || !Game::Read(network + kConnections, begin) || !Game::Read(network + kConnections + 8, end) || end <= begin || end - begin > 8 * 256 ||
            !Game::Read(begin, connection) || !connection || !Game::Read(connection + 0x118, peer))
            return link;
        for (int depth = 0; peer && depth < 10; ++depth)
        {
            uintptr_t vtable = 0;
            if (!Game::Read(peer, vtable)) return link;
            if (vtable == Game::Base() + kWebRtcPeerVtable)
            {
                int64_t ping = 0;
                float loss = 0.f;
                if (!Game::Read(peer + 0x60, ping) || !Game::Read(peer + 0x74, loss)) return link;
                if (ping < 0 || ping > 30000) return link;
                link.ping = static_cast<int>(ping) * 2;
                if (loss >= 0.f && loss <= 1.f) link.loss = loss;
                return link;
            }
#if CLAWZ_RAKNET
            if (vtable == Game::Base() + kRakNetPeerVtable)
            {
                int ping = -1, average = -1;
                if (!Game::Read(peer + 0x10C, ping) || !Game::Read(peer + 0x110, average) || ping > 30000 || average > 30000 || (ping < 0 && average < 0)) return link;
                link.ping = ping >= 0 ? ping : average;
                if (GetTickCount64() - s_rakLossTime < 5000) link.loss = s_rakLoss;
                return link;
            }
#endif
            if (!Game::Read(peer + 8, peer)) return link;
        }
        return link;
    }

    // Read at most four times a second, shared by Ping, Server Info and Tab List (render thread).
    const Link& CurrentLink()
    {
        static Link link;
        static ULONGLONG last = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - last < 250) return link;
        last = now;
        const int before = link.average;
        static float average = -1.f;
        link = ReadLink();
        // Our own average, over about 3 s. The game's (NetworkStatus::mAveragePing) is a running mean in whole ms that
        // rounds down on every update, so on NetherNet it sinks to 0 and stays there.
        average = link.ping < 0 ? -1.f : average < 0.f ? static_cast<float>(link.ping) : average + (link.ping - average) * 0.08f;
        link.average = average < 0.f ? -1 : static_cast<int>(average + 0.5f);
        if (link.average >= 0 && before < 0) Log("ping: server connection found (%d ms, average %d, loss %.3f)", link.ping, link.average, link.loss);
        return link;
    }
    int FreshPing() { return CurrentLink().average; }

    std::string FeaturedName(uintptr_t info) { return kFeaturedName ? Game::ReadString(info + kFeaturedName) : std::string(); }

    // GameConnectionInfo* of the active connection, 0 when there is none.
    uintptr_t ConnectionInfo()
    {
        const uintptr_t network = NetworkSystem();
        uintptr_t composite = 0, connector = 0;
        if (!network || !Game::Read(network + kRemoteConnector, composite) || !composite)
            return 0;
#if CLAWZ_RAKNET
        uintptr_t owner = 0, ownerFlag = 0, session = 0;
        uint8_t ownerAlive = 0;
        int kind = 0;
        if (!Game::Read(composite + 0x50, ownerFlag) || !ownerFlag || !Game::Read(ownerFlag, ownerAlive) || !ownerAlive ||
            !Game::Read(composite + 0x60, owner) || !owner)
            return 0;
        if (Game::Read(owner + 0x18, session) && session) Game::Read(session + 0x18, kind);
        if (!Game::Read(composite + (kind == 2 ? 0x68 : 0x70), connector) || !connector) return 0;
#else // the composite is the connector; as the game's getConnectionInfo: only with a session, and while its handle is alive
        uintptr_t session = 0, active = 0, handle = 0;
        uint8_t alive = 0;
        if (!Game::Read(network + 0x88, session) || !session || !Game::Read(session + 0x18, active) || !active ||
            !Game::Read(composite + 0x68, handle) || !handle || !Game::Read(handle, alive) || !alive)
            return 0;
        connector = composite;
#endif
        __try
        {
            using GetInfoFn = uintptr_t(__fastcall*)(uintptr_t);
            return (*reinterpret_cast<GetInfoFn**>(connector))[3](connector);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
    }

    struct SavedServer { std::string name, host; int port; };

    // Every saved server of every game user on this PC.
    std::vector<SavedServer> ReadSavedServers()
    {
        std::vector<SavedServer> out;
        wchar_t base[MAX_PATH] = {};
        if (!GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH)) return out;
        std::error_code ec;
        const std::filesystem::path users = std::filesystem::path(base) / L"Minecraft Bedrock" / L"Users";
        for (const auto& user : std::filesystem::directory_iterator(users, ec))
        {
            std::ifstream file(user.path() / L"games" / L"com.mojang" / L"minecraftpe" / L"external_servers.txt");
            for (std::string line; std::getline(file, line);)
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                // The name may contain ':', so split from both ends.
                const size_t c1 = line.find(':'), c3 = line.rfind(':');
                if (c1 == std::string::npos || c3 <= c1) continue;
                const size_t c2 = line.rfind(':', c3 - 1);
                if (c2 == std::string::npos || c2 <= c1) continue;
                out.push_back({line.substr(c1 + 1, c2 - c1 - 1), line.substr(c2 + 1, c3 - c2 - 1), atoi(line.c_str() + c3 + 1)});
            }
        }
        return out;
    }

    class PingDisplay : public StyledHud
    {
    public:
        enum { kValue, kHighest, kJitter, kLoss, kLossOnly, kUnit, kColorBy, kGood, kOk };
        PingDisplay() : StyledHud("Ping", "Your ping to the server in ms (multiplayer only)", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeChoice("Ping shown", 0, {"Average", "Current"}).Descs({"Steady: averaged over a few seconds", "The latest measurement, jumps more"}));
            settings.push_back(Setting::MakeToggle("Show highest", false).Desc("The worst ping of the last minute"));
            settings.push_back(Setting::MakeToggle("Show jitter", false).Desc("How much the ping jumps around: low = steady"));
            settings.push_back(Setting::MakeToggle("Show packet loss", true));
            settings.push_back(Setting::MakeToggle("Only when losing packets", true).Under(kLoss).Desc("Hides \"0%\" on a clean connection"));
            settings.push_back(Setting::MakeToggle("Show \"ms\"", true));
            settings.push_back(Setting::MakeToggle("Color by ping", false).In("COLORS"));
            settings.push_back(Setting::MakeSlider("Good below", 80.f, 20.f, 200.f, "%.0f ms").Under(kColorBy).In("COLORS", "Good below"));
            settings.push_back(Setting::MakeSlider("Okay below", 150.f, 50.f, 400.f, "%.0f ms").Under(kColorBy).In("COLORS", "Okay below"));
            rating.Add(this, kColorBy);
            AddStyle();
        }
        void OnFrame() override
        {
            const Link& link = CurrentLink();
            const double now = Seconds();
            if (link.ping < 0) return void((m_samples.clear(), m_jitter = 0.f));
            if (now - m_lastSample < 0.5) return;
            m_lastSample = now;
            if (!m_samples.empty()) m_jitter += (std::fabs(static_cast<float>(link.ping - m_samples.back())) - m_jitter) / 8.f; // smoothed
            m_samples.push_back(link.ping);
            if (m_samples.size() > 120) m_samples.erase(m_samples.begin());
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const Link& link = CurrentLink();
            const bool live = link.average >= 0;
            if (!live && !preview) return {0, 0}; // singleplayer: nothing to show
            const int ms = !live ? 42 : S(kValue).choice == 1 ? link.ping : link.average;
            const char* unit = S(kUnit).on ? " ms" : "";
            char v[24], high[24], jitter[24], loss[24];
            snprintf(v, sizeof v, "%d%s", ms, unit);
            const int highest = live && !m_samples.empty() ? *std::max_element(m_samples.begin(), m_samples.end()) : 61;
            snprintf(high, sizeof high, "%d%s", highest, unit);
            snprintf(jitter, sizeof jitter, "%.0f%s", live ? m_jitter : 3.f, unit);
            const float l = live ? link.loss : 0.012f;
            snprintf(loss, sizeof loss, l * 100.f < 9.95f && l > 0.f ? "%.1f%%" : "%.0f%%", l * 100.f);
            HudPart parts[4];
            int n = 0;
            parts[n++] = {"PING", v, Rate(ms)};
            if (S(kHighest).on) parts[n++] = {"MAX", high, Rate(highest)};
            if (S(kJitter).on) parts[n++] = {"JITTER", jitter};
            if (S(kLoss).on && l >= 0.f && (!S(kLossOnly).on || l * 100.f >= 0.5f)) parts[n++] = {"LOSS", loss, S(kColorBy).on ? rating.Color(l < 0.01f ? 0 : l < 0.05f ? 1 : 2) : 0};
            return Parts(dl, pos, parts, n);
        }

    private:
        ImU32 Rate(int ms) const
        {
            if (!settings[kColorBy].on) return 0;
            return rating.Color(ms < settings[kGood].value ? 0 : ms < settings[kOk].value ? 1 : 2);
        }
        RatingLook rating;
        std::vector<int> m_samples; // the last minute
        double m_lastSample = 0.0;
        float m_jitter = 0.f;
    };

    class ServerInfo : public StyledHud
    {
    public:
        enum { kAddress, kFormat, kHideAddress, kPlayers, kPing, kTime, kLayout, kSeparator };
        ServerInfo() : StyledHud("Server Info", "Server address, players online, ping and how long you've been on", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Show address", true));
            settings.push_back(Setting::MakeChoice("Show address as", 0, {"Server name", "Address", "IP"})
                                   .Under(kAddress)
                                   .Descs({"The name from your server list, e.g. \"Hive\" (the address when it's not in the list)",
                                           "The address you typed, e.g. play.example.net",
                                           "The server's IP address and port"}));
            settings.push_back(Setting::MakeToggle("Hide numbers (streaming)", false).Under(kAddress).Desc("Never shows the IP"));
            settings.push_back(Setting::MakeToggle("Show players", true));
            settings.push_back(Setting::MakeToggle("Show ping", true));
            settings.push_back(Setting::MakeToggle("Show session time", true));
            settings.push_back(Setting::MakeChoice("Layout", 0, {"One line", "Rows"}));
            settings.push_back(Setting::MakeChoice("Separator", 0, {"\xC2\xB7", "|", "/", "-"}).Under(kLayout, 0));
            AddStyle();
        }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const ULONGLONG now = GetTickCount64();
            if (now - m_lastPoll >= 500) Poll(now);
            const bool online = !m_ip.empty();
            if (!online && !preview) return {0, 0};
            struct Item { const char* label; std::string value; };
            std::vector<Item> items;
            auto add = [&](const char* label, const std::string& part) {
                if (!part.empty()) items.push_back({label, part});
            };
            if (S(kAddress).on)
            {
                const int format = S(kFormat).choice;
                const std::string typed = m_host.empty() ? m_ip : m_host;
                std::string a = !online ? (format == 0 ? "Example Server" : format == 1 ? "play.example.net" : "203.0.113.7:19132")
                                : format == 0 && !m_name.empty() ? m_name
                                : format != 2 ? typed
                                              : m_ip + ":" + std::to_string(m_port);
                // A typed numeric address is the IP too.
                const bool numeric = online && (format == 2 || (format != 2 && m_name.empty() && typed == m_ip));
                if (S(kHideAddress).on && numeric) a = "hidden";
                add("SERVER", a);
            }
            if (S(kPlayers).on)
            {
                const int players = online ? m_players : 12;
                add("PLAYERS", std::to_string(players) + (S(kLayout).choice == 1 ? "" : players == 1 ? " player" : " players"));
            }
            if (S(kPing).on)
            {
                const int ms = online ? FreshPing() : 42;
                if (ms >= 0) add("PING", std::to_string(ms) + " ms");
            }
            if (S(kTime).on)
            {
                const ULONGLONG s = online ? (now - m_since) / 1000 : 754;
                char t[24];
                if (s >= 3600) snprintf(t, sizeof t, "%llu:%02llu:%02llu", s / 3600, s / 60 % 60, s % 60);
                else snprintf(t, sizeof t, "%llu:%02llu", s / 60, s % 60);
                add("TIME", t);
            }
            if (items.empty()) items.push_back({"SERVER", "online"});
            if (S(kLayout).choice == 1)
            {
                HudPart parts[4];
                int n = 0;
                for (const Item& item : items) parts[n++] = {item.label, item.value.c_str()};
                return Parts(dl, pos, parts, n, true);
            }
            static const char* kSeparators[] = {"  \xC2\xB7  ", "  |  ", "  /  ", "  -  "};
            std::string v;
            for (const Item& item : items) v += (v.empty() ? "" : kSeparators[std::clamp(S(kSeparator).choice, 0, 3)]) + item.value;
            return Pill(dl, pos, "SERVER", v.c_str());
        }

    private:
        void Poll(ULONGLONG now)
        {
            m_lastPoll = now;
            std::vector<std::string> names;
            Game::PlayerListNames(World::Level(), names);
            m_players = static_cast<int>(names.size());
            const uintptr_t info = ConnectionInfo();
            const std::string ip = info ? Game::ReadString(info + kHostIp) : "";
            const std::string host = info ? Game::ReadString(info + kHostTyped) : "";
            int port = 0;
            if (info) Game::Read(info + kHostPort, port);
            if (ip == m_ip && host == m_host && port == m_port) return;
            m_ip = ip, m_host = host, m_port = port, m_since = now; // new server: the session restarts
            m_name = info ? FeaturedName(info) : "";
            if (ip.empty()) return;
            Log("serverinfo: connected, address length %zu, port %d", host.size(), port);
            if (m_name.empty())
                for (const SavedServer& s : ReadSavedServers())
                    if (s.port == port && _stricmp(s.host.c_str(), host.c_str()) == 0) m_name = s.name;
        }

        ULONGLONG m_lastPoll = 0, m_since = 0;
        std::string m_ip, m_host, m_name;
        int m_port = 0, m_players = 0;
    };
}

Module* CreatePing()
{
#if CLAWZ_RAKNET
    // Packet loss on RakNet servers only; the ping itself needs no hook.
    s_getStatistics = reinterpret_cast<GetStatisticsFn>(Sigs::Resolve(Sigs::RakPeerGetStatistics));
    Hook(Sigs::Resolve(Sigs::RakPeerGetAveragePing), &hkGetAveragePing, reinterpret_cast<void**>(&oGetAveragePing), "RakPeer::GetAveragePing");
#endif
    return new PingDisplay();
}

Module* CreateServerInfo() { return new ServerInfo(); }

namespace ServerStatus
{
    // Average ping in ms, -1 when not on a server.
    int Ping() { return FreshPing(); }
    // On a server whose address or featured name contains `part` (lower case).
    bool AddressContains(const char* part)
    {
        const uintptr_t info = ConnectionInfo();
        if (!info) return false;
        std::string all = Game::ReadString(info + kHostTyped) + " " + FeaturedName(info);
        for (char& c : all) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return all.find(part) != std::string::npos;
    }
    bool Online() { return CurrentLink().average >= 0; }
    // Featured / saved name or the typed address; empty when not on a server (the raw IP is never handed out).
    std::string Name()
    {
        const uintptr_t info = ConnectionInfo();
        if (!info || Game::ReadString(info + kHostIp).empty()) return {};
        const std::string featured = FeaturedName(info), host = Game::ReadString(info + kHostTyped);
        return !featured.empty() ? featured : host == Game::ReadString(info + kHostIp) ? std::string() : host;
    }
}
