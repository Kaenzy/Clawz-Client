// Packs that are put into the game's folder while it runs (shared\Launcher\PackImport.cs, or by hand) show up in its list. Only the
// game's thread touches its repository: the list is read again, the active packs stay as they are.
// refreshPacks alone skips a folder that was read once, so the resource_packs folder is marked as not read first. The game then
// compares the folder with the packs it knows: those stay the same objects, a server's packs come from other sources (RENDERING.md).
#include "game.h"
#include "menu.h"
#include <algorithm>
#include <filesystem>
#include <set>
#include <string>
#include <vector>
#ifndef CLAWZ_HOST
namespace Ui { void NotifyInfo(const char*, const char*, unsigned, float); }

namespace PackRefresh
{
    namespace
    {
        std::wstring Folder()
        {
            wchar_t path[MAX_PATH];
            const DWORD len = GetEnvironmentVariableW(L"APPDATA", path, MAX_PATH);
            return len && len < MAX_PATH ? std::wstring(path) + L"\\Minecraft Bedrock\\Users\\Shared\\games\\com.mojang\\resource_packs" : L"";
        }

        struct Signals
        {
            HANDLE request = CreateEventW(nullptr, FALSE, FALSE, L"Local\\Clawz.PackRefresh");
            HANDLE changes = INVALID_HANDLE_VALUE;
            std::set<std::wstring> known; // the folders in it at the last look
            Signals() { Watch(); Added(); }
            // Whether a folder is there that wasn't. A deleted pack needs nothing: the game does that itself.
            bool Added()
            {
                std::set<std::wstring> now;
                std::error_code ec;
                for (std::filesystem::directory_iterator it(Folder(), ec), end; !ec && it != end; it.increment(ec))
                    now.insert(it->path().filename().wstring());
                const bool added = !std::includes(known.begin(), known.end(), now.begin(), now.end());
                known = std::move(now);
                return added;
            }
            // The folder can be deleted (with the last pack) and made again: the old handle then watches nothing.
            void Watch()
            {
                if (changes != INVALID_HANDLE_VALUE) FindCloseChangeNotification(changes);
                changes = INVALID_HANDLE_VALUE;
                if (const auto folder = Folder(); !folder.empty())
                    changes = FindFirstChangeNotificationW(folder.c_str(), FALSE, FILE_NOTIFY_CHANGE_DIR_NAME);
            }
            ~Signals()
            {
                if (request) CloseHandle(request);
                if (changes != INVALID_HANDLE_VALUE) FindCloseChangeNotification(changes);
            }
        };
        enum Result { kNone, kUpdated, kNotTaken };
        std::atomic<bool> pending{false};
        std::atomic<int> result{kNone};
        Signals& Events() { static Signals signals; return signals; }

        struct Id
        {
            uint64_t high = 0, low = 0;
            bool operator==(const Id&) const = default;
        };

        // The launcher names a pack's folder after its id.
        bool ParseId(const std::wstring& name, Id& out)
        {
            if (name.size() != 36) return false;
            uint64_t part[2] = {};
            int digits = 0;
            for (size_t i = 0; i < name.size(); ++i)
            {
                const wchar_t c = name[i];
                if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != L'-') return false; continue; }
                const int v = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
                if (v < 0) return false;
                auto& half = part[digits++ / 16];
                half = half << 4 | static_cast<uint64_t>(v);
            }
            out = {part[0], part[1]};
            return true;
        }

        // Folders put there in the last minutes: the ids to look for, and whether one is still being copied.
        std::vector<Id> NewFolders(bool& unfinished)
        {
            namespace fs = std::filesystem;
            std::vector<Id> ids;
            std::error_code ec;
            const auto now = fs::file_time_type::clock::now();
            for (fs::directory_iterator it(Folder(), ec), end; !ec && it != end; it.increment(ec))
            {
                std::error_code e;
                if (!it->is_directory(e) || now - it->last_write_time(e) > std::chrono::minutes(2) || e) continue;
                if (!fs::exists(it->path() / L"manifest.json", e)) unfinished = true;
                if (Id id; ParseId(it->path().filename().wstring(), id)) ids.push_back(id);
            }
            return ids;
        }

        std::vector<Id> Listed(uintptr_t repo)
        {
            std::vector<Id> ids;
            uintptr_t list = 0, at = 0, end = 0;
            if (!Game::Read(repo + Off::kPackList, list) || !Game::Read(list, at) || !Game::Read(list + 8, end) || end < at ||
                end - at > 65536 * Off::kPackListStride) return ids;
            for (; at < end; at += Off::kPackListStride)
            {
                uintptr_t p = 0;
                Id id;
                if (Game::Read(at + 0x10, p) && Game::Read(p, p) && Game::Read(p + 8, p) && Game::Read(p, p) &&
                    Game::Read(p + Off::kManifestId, id)) ids.push_back(id);
            }
            return ids;
        }

        // The source of the player's resource_packs folder (not a world's, the game's own or the development one).
        uintptr_t FolderSource(uintptr_t repo)
        {
            uintptr_t factory = 0, vt = 0, get = 0, at = 0, end = 0;
            if (!Game::Read(repo + Off::kPackFactory, factory) || !Game::Read(factory, vt) ||
                !Game::Read(vt + Off::kGetDirectorySourceSlot * sizeof(uintptr_t), get) || get != Game::Base() + Off::kGetDirectorySource ||
                !Game::Read(factory + Off::kDirectorySources, at) || !Game::Read(factory + Off::kDirectorySources + 8, end) ||
                end < at || end - at > 8192 * sizeof(uintptr_t)) return 0;
            for (; at < end; at += sizeof(uintptr_t))
            {
                uintptr_t source = 0;
                if (!Game::Read(at, source) || !Game::Read(source, vt) || vt != Game::Base() + Off::kDirectorySourceVtable) continue;
                auto path = Game::ReadString(source + Off::kSourcePath);
                std::replace(path.begin(), path.end(), '\\', '/');
                while (path.ends_with('/')) path.pop_back();
                if (path.ends_with("/com.mojang/resource_packs")) return source;
            }
            return 0;
        }
    }

    // Present thread. Several changes at once = one refresh.
    void Poll()
    {
        if (g_unload) return;
        static ULONGLONG next = 0, due = 0;
        const auto now = GetTickCount64();
        if (now < next) return;
        next = now + 200;
        auto& s = Events();
        if (s.changes != INVALID_HANDLE_VALUE && WaitForSingleObject(s.changes, 0) == WAIT_OBJECT_0)
        {
            if (!FindNextChangeNotification(s.changes) || GetFileAttributesW(Folder().c_str()) == INVALID_FILE_ATTRIBUTES) s.Watch();
            if (s.Added()) due = now + 800;
        }
        else if (static ULONGLONG look = 0; s.changes == INVALID_HANDLE_VALUE && now >= look) // no folder: made again by now?
        {
            look = now + 2000;
            s.Watch();
            if (s.changes != INVALID_HANDLE_VALUE && s.Added()) due = now + 800;
        }
        // Explicit requests also handle double-clicking an already installed pack.
        if (s.request && WaitForSingleObject(s.request, 0) == WAIT_OBJECT_0)
        {
            due = now + 400;
            s.Watch();
            s.Added();
        }
        if (due && now >= due) { due = 0; pending = true; }
        switch (result.exchange(kNone))
        {
        case kUpdated: Ui::NotifyInfo("Resource packs updated", "Settings > Global Resources > My Packs", 0xE81E, 4.f); break;
        case kNotTaken: Ui::NotifyInfo("Pack not loaded", "Minecraft couldn't read it", 0xE783, 4.f); break;
        default: break;
        }
    }

    void Tick()
    {
        static ULONGLONG wait = 0;
        static int tries = 0;
        if (!pending || g_unload || GetTickCount64() < wait) return;
        const auto ci = Game::ClientInstance();
        uintptr_t game = 0, repo = 0, vt = 0, fn = 0;
        if (!ci || !Game::Read(ci + Off::kMinecraftGame, game) || !game ||
            !Game::Read(game + Off::kPackRepository, repo) || !repo ||
            !Game::Read(repo, vt) || vt != Game::Base() + Off::kPackRepositoryVtable ||
            !Game::Read(vt + Off::kRefreshPacksSlot * sizeof(uintptr_t), fn) ||
            fn != Game::Base() + Off::kRefreshPacks) return;

        // Once more in a second: a folder is still being copied, or the game was reading its packs itself.
        const auto again = [&] { wait = GetTickCount64() + 1000; return ++tries < 20; };
        bool unfinished = false;
        const auto expected = NewFolders(unfinished);
        if (unfinished && again()) return;

        const auto source = FolderSource(repo);
        const auto before = Listed(repo).size();
        if (source) Game::Write(source + Off::kSourceLoaded, uint8_t{0});
        reinterpret_cast<void (*)(uintptr_t)>(fn)(repo);
        uint8_t loaded = 0;
        if (source && (!Game::Read(source + Off::kSourceLoaded, loaded) || !loaded) && again()) return;

        const auto listed = Listed(repo);
        const bool all = std::all_of(expected.begin(), expected.end(),
            [&](const Id& id) { return std::find(listed.begin(), listed.end(), id) != listed.end(); });
        Log("packs: read the folder again: %zu -> %zu packs, %zu new folders%s%s", before, listed.size(), expected.size(),
            all ? "" : ", not all in the list", source ? "" : ", folder source not found");
        pending = false;
        wait = 0;
        tries = 0;
        result = source && all ? kUpdated : kNotTaken;
    }
}
#endif
