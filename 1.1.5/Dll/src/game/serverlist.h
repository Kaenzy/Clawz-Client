#pragma once
// The game's saved servers (minecraftpe\external_servers.txt, "index:name:host:port" per line) matched
// to the address we are connected to: a background thread resolves every saved host (refreshed when
// the file changes, at most once a minute).
#include <string>

namespace ServerList
{
    // Saved server whose host resolves to `address` ("a.b.c.d:port" as RakNet reports it); false when
    // none matches (yet: the first call starts the lookup).
    bool Lookup(const std::string& address, std::string& name, std::string& host);
    void Shutdown(); // waits for a running lookup (before the DLL unloads)
}
