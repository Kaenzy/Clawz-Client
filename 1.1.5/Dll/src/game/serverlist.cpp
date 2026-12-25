#include <winsock2.h>
#include <ws2tcpip.h>
#include "serverlist.h"
#include "config.h"
#include "packs.h"
#include "menu.h"
#include <mutex>
#include <thread>
#include <vector>
#pragma comment(lib, "ws2_32.lib")

namespace ServerList
{
    namespace
    {
        struct Entry { std::string address, name, host; }; // address = "ip:port"
        std::mutex s_lock;
        std::vector<Entry> s_entries;
        std::thread s_worker;
        bool s_running = false;
        ULONGLONG s_lastRun = 0;
        FILETIME s_lastWrite{};

        void Resolve(std::string text)
        {
            WSADATA wsa;
            const bool ws = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
            std::vector<Entry> found;
            for (size_t at = 0; at < text.size();)
            {
                size_t end = text.find('\n', at);
                if (end == std::string::npos) end = text.size();
                std::string line = text.substr(at, end - at);
                at = end + 1;
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                // index:name:host:port (the name may contain ':', so split from both ends)
                const size_t c1 = line.find(':'), c3 = line.rfind(':');
                if (c1 == std::string::npos || c3 <= c1) continue;
                const size_t c2 = line.rfind(':', c3 - 1);
                if (c2 == std::string::npos || c2 <= c1) continue;
                const std::string name = line.substr(c1 + 1, c2 - c1 - 1), host = line.substr(c2 + 1, c3 - c2 - 1), port = line.substr(c3 + 1);
                if (host.empty() || port.empty()) continue;
                addrinfo hints{}, *res = nullptr;
                hints.ai_family = AF_INET; // RakNet's address is IPv4 for these servers
                hints.ai_socktype = SOCK_DGRAM;
                if (!ws || getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0) continue;
                for (addrinfo* r = res; r; r = r->ai_next)
                {
                    const auto* in = reinterpret_cast<const sockaddr_in*>(r->ai_addr);
                    char ip[32];
                    inet_ntop(AF_INET, &in->sin_addr, ip, sizeof ip);
                    found.push_back({std::string(ip) + ":" + port, name, host + (port == "19132" ? "" : ":" + port)});
                }
                freeaddrinfo(res);
            }
            if (ws) WSACleanup();
            Log("serverlist: %zu addresses from the saved servers", found.size());
            std::lock_guard<std::mutex> g(s_lock);
            s_entries = std::move(found);
            s_running = false;
        }

        // Start a lookup when the file changed or a minute passed (addresses can change).
        void Refresh()
        {
            const std::wstring path = Config::Directory() + L"games\\com.mojang\\minecraftpe\\external_servers.txt";
            WIN32_FILE_ATTRIBUTE_DATA info{};
            if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return;
            const ULONGLONG now = GetTickCount64();
            const bool changed = CompareFileTime(&info.ftLastWriteTime, &s_lastWrite) != 0;
            {
                std::lock_guard<std::mutex> g(s_lock);
                if (s_running || (!changed && s_lastRun && now - s_lastRun < 60000)) return;
                s_running = true;
            }
            s_lastRun = now;
            s_lastWrite = info.ftLastWriteTime;
            if (s_worker.joinable()) s_worker.join(); // finished (s_running was false)
            s_worker = std::thread(Resolve, Packs::ReadText(path));
        }
    }

    bool Lookup(const std::string& address, std::string& name, std::string& host)
    {
        Refresh();
        // Exact ip:port first; else the same IP on another port (servers often answer on a different
        // port than the saved one, e.g. ultramine.net: saved 19132, connected 19133).
        const std::string ip = address.substr(0, address.rfind(':'));
        std::lock_guard<std::mutex> g(s_lock);
        const Entry* match = nullptr;
        for (const Entry& e : s_entries)
            if (e.address == address) { match = &e; break; }
            else if (!match && e.address.substr(0, e.address.rfind(':')) == ip) match = &e;
        if (!match) return false;
        name = match->name;
        host = match->host.substr(0, match->host.find(':')); // the port shown would be the saved one
        return true;
    }

    void Shutdown()
    {
        if (s_worker.joinable()) s_worker.join();
    }
}
