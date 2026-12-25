// Resource packs at runtime. ClientInstance +0x30 = MinecraftGame, MinecraftGame +0x1F0 =
// ResourcePackManager. MinecraftGame's loadGlobalPacks @0x14012D930 (game) reads
// global_resource_packs.json into a stack (via 0x14012D9E0, with the pack repository at game +0x1E0),
// swaps it into ResourcePackManager +0xA0 and calls 0x1407FF910, which composes the full stack and
// notifies the listeners (vtable +8). The only listener is MinecraftGame (subobject +0x40):
// onActiveResourcePacksChanged -> full resource reload @0x1401403D0 (game, rpm, bool, 0).
#include "packs.h"
#include "game.h"
#include "config.h"
#include "modules.h"
#include "menu.h"
#include "state.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <cstring>

namespace
{
    using LoadGlobalFn = void(__fastcall*)(void* game);
    using ReloadFn = void(__fastcall*)(void* game, void* packManager, bool force, void* unused);
    LoadGlobalFn fnLoadGlobal = nullptr;
    ReloadFn fnReload = nullptr;
    void** s_gameVTable = nullptr;
    void** s_rpmVTable = nullptr;

    std::vector<Packs::Info> s_installed;
    std::atomic<bool> s_applying = false;
    ULONGLONG s_scannedAt = 0;

    std::wstring Root() { return Config::Directory() + L"games\\com.mojang\\"; }

    std::string Utf8(const std::wstring& w)
    {
        std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), static_cast<int>(s.size()), nullptr, nullptr);
        if (!s.empty() && s.back() == 0) s.pop_back();
        return s;
    }

    std::string Lower(std::string s)
    {
        for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return s;
    }

    // "version": [1, 0, 0] at or after `from`.
    void JsonVersion(const std::string& json, size_t from, int out[3])
    {
        size_t i = json.find("\"version\"", from);
        if (i == std::string::npos || (i = json.find('[', i)) == std::string::npos) return;
        for (int k = 0; k < 3; ++k)
        {
            while (i < json.size() && !isdigit(static_cast<unsigned char>(json[i]))) ++i;
            out[k] = atoi(json.c_str() + i);
            while (i < json.size() && isdigit(static_cast<unsigned char>(json[i]))) ++i;
        }
    }

    uintptr_t ClientInstance()
    {
        const uintptr_t renderer = Game::GameRendererPtr();
        uintptr_t client = 0;
        return renderer && Game::Read(renderer + 0x1430, client) ? client : 0;
    }

    // First pointer in [obj, obj+range) whose object has the given vtable; returns its offset or -1.
    int FindMember(uintptr_t obj, int range, void** vtable, uintptr_t& out, int from = 0)
    {
        for (int off = from; vtable && off < range; off += 8)
        {
            uintptr_t p = 0;
            void** vt = nullptr;
            if (Game::Read(obj + off, p) && p && Game::Read(p, vt) && vt == vtable)
            {
                out = p;
                return off;
            }
        }
        return -1;
    }

    uintptr_t MinecraftGame()
    {
        const uintptr_t client = ClientInstance();
        uintptr_t game = 0;
        return client && FindMember(client, 0x400, s_gameVTable, game) >= 0 ? game : 0;
    }
}

namespace Packs
{
    void Init()
    {
        fnReload = reinterpret_cast<ReloadFn>(Modules::FindPattern(
            "40 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 60 F8 FF FF 48 81 EC A0 08 00 00 48 C7 45 70 FE FF FF FF"));
        // loadGlobalPacks: generic prologue, so by address (1.1.5.0) and checked: prologue, then its
        // call to the stack loader at +0x2D.
        auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        uint8_t* load = base + 0x12D930;
        static const uint8_t kHead[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x50, 0x48, 0xC7, 0x44, 0x24, 0x28, 0xFE, 0xFF, 0xFF, 0xFF};
        if (!memcmp(load, kHead, sizeof kHead) && load[0x2D] == 0xE8 && load + 0x32 + *reinterpret_cast<int32_t*>(load + 0x2E) == base + 0x12D9E0)
            fnLoadGlobal = reinterpret_cast<LoadGlobalFn>(load);
        s_gameVTable = Game::FindVTable(".?AVMinecraftGame@@");
        s_rpmVTable = Game::FindVTable(".?AVResourcePackManager@@");
        Log("packs: loadGlobal %p, reload %p, MinecraftGame vt %p", fnLoadGlobal, fnReload, s_gameVTable);
    }

    std::string ReadText(const std::wstring& path)
    {
        std::string data;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return data;
        LARGE_INTEGER size{};
        if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (1 << 20))
        {
            data.resize(static_cast<size_t>(size.QuadPart));
            DWORD read = 0;
            if (!ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &read, nullptr)) read = 0;
            data.resize(read);
        }
        CloseHandle(h);
        return data;
    }

    // The string value of the first "key" at or after `from` (simple JSON; enough for manifests).
    std::string JsonString(const std::string& json, const char* key, size_t from, size_t* end)
    {
        const std::string k = std::string("\"") + key + "\"";
        size_t i = json.find(k, from);
        if (i == std::string::npos) return {};
        i = json.find(':', i + k.size());
        if (i == std::string::npos) return {};
        i = json.find('"', i);
        if (i == std::string::npos) return {};
        std::string out;
        for (++i; i < json.size() && json[i] != '"'; ++i)
        {
            if (json[i] == '\\' && i + 1 < json.size()) ++i;
            out += json[i];
        }
        if (end) *end = i;
        return out;
    }

    // Pack names carry section-sign color codes (§x), often as a bare Latin-1 0xA7 byte.
    std::string CleanName(const std::string& raw)
    {
        std::string s;
        for (size_t i = 0; i < raw.size(); ++i)
        {
            const unsigned char c = static_cast<unsigned char>(raw[i]);
            if (c == 0xC2 && i + 1 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0xA7) { i += 2; continue; }
            if (c == 0xA7) { ++i; continue; }
            s += raw[i];
        }
        if (!s.empty() && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), -1, nullptr, 0))
        {
            std::wstring w(MultiByteToWideChar(1252, 0, s.c_str(), -1, nullptr, 0), L'\0'); // not UTF-8: Windows-1252
            MultiByteToWideChar(1252, 0, s.c_str(), -1, w.data(), static_cast<int>(w.size()));
            if (!w.empty() && w.back() == 0) w.pop_back();
            s = Utf8(w);
        }
        const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }

    const std::vector<Info>& Installed(bool refresh)
    {
        const ULONGLONG now = GetTickCount64();
        if (!refresh && s_scannedAt && now - s_scannedAt < 4000) return s_installed;
        s_scannedAt = now;
        s_installed.clear();

        const std::wstring root = Root();
        std::vector<std::string> active;
        const std::string global = ReadText(root + L"minecraftpe\\global_resource_packs.json");
        for (size_t at = 0;;)
        {
            size_t end = 0;
            const std::string id = JsonString(global, "pack_id", at, &end);
            if (id.empty()) break;
            active.push_back(Lower(id));
            at = end + 1;
        }
        for (const wchar_t* sub : {L"resource_packs", L"development_resource_packs"})
        {
            const std::wstring dir = root + sub + L"\\";
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((dir + L"*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do
            {
                const std::wstring name = fd.cFileName;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || name == L"." || name == L"..") continue;
                Info p;
                p.dir = dir + name + L"\\";
                const std::string manifest = ReadText(p.dir + L"manifest.json");
                if (manifest.empty()) continue;
                size_t header = manifest.find("\"header\"");
                if (header == std::string::npos) header = 0;
                p.uuid = Lower(JsonString(manifest, "uuid", header));
                if (p.uuid.empty()) continue;
                p.name = CleanName(JsonString(manifest, "name", header));
                if (p.name.empty()) p.name = Utf8(name);
                p.desc = CleanName(JsonString(manifest, "description", header));
                JsonVersion(manifest, header, p.version);
                for (size_t i = 0; i < active.size(); ++i)
                    if (active[i] == p.uuid) p.priority = static_cast<int>(i);
                s_installed.push_back(std::move(p));
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        std::sort(s_installed.begin(), s_installed.end(), [](const Info& a, const Info& b) {
            if ((a.priority >= 0) != (b.priority >= 0)) return a.priority >= 0;
            if (a.priority != b.priority) return a.priority < b.priority;
            return a.name < b.name;
        });
        return s_installed;
    }

    bool CanApply() { return fnLoadGlobal && MinecraftGame(); }
    bool Applying() { return s_applying; }

    bool Apply(const std::vector<const Info*>& active)
    {
        const uintptr_t game = MinecraftGame();
        if (!fnLoadGlobal || !game) return false;

        // Same layout the game writes.
        std::string json = "[";
        for (size_t i = 0; i < active.size(); ++i)
        {
            char entry[160];
            snprintf(entry, sizeof entry, "%s\n\t{\n\t\t\"pack_id\" : \"%s\",\n\t\t\"version\" : [ %d, %d, %d ]\n\t}", i ? "," : "",
                     active[i]->uuid.c_str(), active[i]->version[0], active[i]->version[1], active[i]->version[2]);
            json += entry;
        }
        json += active.empty() ? "]" : "\n]";

        const std::wstring path = Root() + L"minecraftpe\\global_resource_packs.json";
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            Log("packs: cannot write global_resource_packs.json (%lu)", GetLastError());
            return false;
        }
        DWORD written = 0;
        const bool ok = WriteFile(h, json.data(), static_cast<DWORD>(json.size()), &written, nullptr) && written == json.size();
        CloseHandle(h);
        if (!ok) return false;

        Log("packs: applying %zu global pack(s)", active.size());
        s_applying = true; // loadGlobalPacks runs the resource reload synchronously (see Applying())
        fnLoadGlobal(reinterpret_cast<void*>(game));
        s_applying = false;
        s_scannedAt = 0; // rescan with the new priorities
        return true;
    }

    void Probe()
    {
        const uintptr_t client = ClientInstance(), game = MinecraftGame();
        Log("packs: ClientInstance %p, MinecraftGame %p", reinterpret_cast<void*>(client), reinterpret_cast<void*>(game));
        if (!game) return;
        uintptr_t rpm = 0;
        for (int from = 0; from < 0x800;)
        {
            const int o = FindMember(game, 0x800, s_rpmVTable, rpm, from);
            if (o < 0) break;
            Log("packs: ResourcePackManager %p at MinecraftGame +0x%X", reinterpret_cast<void*>(rpm), o);
            from = o + 8;
        }
        Log("packs: LevelRendererPlayer %p", reinterpret_cast<void*>(LevelRendererPlayer()));
        for (const Info& p : Installed(true))
            Log("packs: %s %s v%d.%d.%d priority %d", p.uuid.c_str(), p.name.c_str(), p.version[0], p.version[1], p.version[2], p.priority);
    }

    // In a world: ClientInstance +0x28 -> +0x40 = LevelRenderer, which embeds its LevelRendererPlayer
    // at +0x918 (the object its AppPlatformListener forwards suspend / resume to).
    uintptr_t LevelRendererPlayer()
    {
        static void** lrVt = Game::FindVTable(".?AVLevelRenderer@@");
        static void** lrpVt = Game::FindVTable(".?AVLevelRendererPlayer@@");
        const uintptr_t client = ClientInstance();
        uintptr_t holder = 0, lr = 0;
        void** vt = nullptr;
        if (!client || !lrVt || !lrpVt || !Game::Read(client + 0x28, holder) || !holder || !Game::Read(holder + 0x40, lr) || !lr ||
            !Game::Read(lr, vt) || vt != lrVt || !Game::Read(lr + 0x918, vt) || vt != lrpVt)
            return 0;
        return lr + 0x918;
    }

    // What the game does around an app suspend / resume: LevelRendererPlayer vtable[4] drops every
    // render chunk's mesh, vtable[5] resets the chunk grid (0x1405AFAA0 with true) so all chunks are
    // tessellated again, now with the current texture atlas.
    // Also the ItemRenderer's per-item texture table (global vector of 0x58-byte entries @0x141922C58,
    // filled once while empty): its teardown @0x141094DD0 destroys and frees it, the next item draw
    // fills it again from the new textures. Without it hotbar / inventory icons stay scrambled.
    // Held items (first and third person) are tessellated once per item into a cache of render calls
    // (mesh + texture) owned by the ItemInHandRenderer, and the EntityRenderDispatcher's item renderer
    // keeps a similar mesh cache; both are only dropped on an app suspend, so after a pack switch they
    // keep drawing with the old atlas. EntityRenderDispatcher = global @0x141921DF8, ItemInHandRenderer
    // = its +0x28. Each is an AppPlatformListener (the dispatcher at +0, the ItemInHandRenderer at
    // +0x98); listener vtable[3] (0x14055D8E0 / 0x1405A2270) clears the cache, rebuilt on the next draw.
    void ClearItemCaches()
    {
        static void** erdVt = Game::FindVTable(".?AVEntityRenderDispatcher@@");
        static void** iihrVt = Game::FindVTable(".?AVItemInHandRenderer@@");
        auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        using Fn = void(__fastcall*)(uintptr_t listener);
        uintptr_t disp = 0, hand = 0;
        void** vt = nullptr;
        if (!erdVt || !Game::Read(reinterpret_cast<uintptr_t>(base) + 0x1921DF8, disp) || !disp || !Game::Read(disp, vt) || vt != erdVt)
        {
            Log("packs: entity render dispatcher not found (held items may stay stale)");
            return;
        }
        if (vt[3] == base + 0x55D8E0) reinterpret_cast<Fn>(vt[3])(disp);
        if (iihrVt && Game::Read(disp + 0x28, hand) && hand && Game::Read(hand, vt) && vt == iihrVt && Game::Read(hand + 0x98, vt) && vt &&
            vt[3] == base + 0x5A2270)
            reinterpret_cast<Fn>(vt[3])(hand + 0x98);
        else
            Log("packs: item in hand renderer not found (held items may stay stale)");
    }

    // Textures: one mce::TextureGroup (std::map<ResourceLocation, TexturePair> with the head at +0,
    // node key +0x20 = path std::string + int file system +0x40, value +0x68; every TexturePtr registers
    // itself in a list at +0x30) holds every texture. The pack reload rebuilds the atlases and a part of
    // the files, but ~850 loaded ones (GUI, single item textures, armor models, enchant glint, map...)
    // keep the old pack's pixels. Snapshot each texture's GPU handle (pair +0x30) before the reload; after
    // it, unchanged files are loaded again with the group's sync loader 0x140737210 (group, out, location),
    // which replaces the node's pair in place (TexturePtrs stay valid; a missing file leaves it alone).
    namespace
    {
        std::unordered_map<uintptr_t, uint64_t> s_textureSnap; // pair -> GPU handle before the reload

        uintptr_t TextureGroup(uintptr_t& head, uintptr_t& root)
        {
            static void** erdVt = Game::FindVTable(".?AVEntityRenderDispatcher@@");
            static void** iihrVt = Game::FindVTable(".?AVItemInHandRenderer@@");
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            uintptr_t disp = 0, hand = 0, group = 0;
            void** vt = nullptr;
            // ItemInHandRenderer +0x2A0 = its glint TexturePtr, whose first field is the group.
            if (!erdVt || !Game::Read(base + 0x1921DF8, disp) || !disp || !Game::Read(disp, vt) || vt != erdVt || !Game::Read(disp + 0x28, hand) ||
                !hand || !Game::Read(hand, vt) || vt != iihrVt || !Game::Read(hand + 0x2A0, group) || !group || !Game::Read(group, head) || !head ||
                !Game::Read(head + 8, root))
                return 0;
            return group;
        }

        void WalkMap(uintptr_t node, uintptr_t head, std::vector<uintptr_t>& out, int depth = 0)
        {
            uint8_t nil = 1;
            if (!node || node == head || depth > 64 || out.size() > 20000 || !Game::Read(node + 0x19, nil) || nil) return;
            out.push_back(node);
            uintptr_t l = 0, r = 0;
            Game::Read(node, l);
            Game::Read(node + 0x10, r);
            WalkMap(l, head, out, depth + 1);
            WalkMap(r, head, out, depth + 1);
        }

        std::vector<uintptr_t> TextureNodes(uintptr_t& group)
        {
            std::vector<uintptr_t> nodes;
            uintptr_t head = 0, root = 0;
            if ((group = TextureGroup(head, root))) WalkMap(root, head, nodes);
            return nodes;
        }

        std::string ReadStd(uintptr_t s)
        {
            uint64_t size = 0, cap = 0;
            if (!Game::Read(s + 0x10, size) || !Game::Read(s + 0x18, cap) || size > 512) return {};
            uintptr_t data = s;
            if (cap > 15 && !Game::Read(s, data)) return {};
            std::string out(size, '\0');
            return Game::Read(reinterpret_cast<const void*>(data), out.data(), size) ? out : std::string();
        }
    }

    void SnapshotTextures()
    {
        uintptr_t group = 0;
        s_textureSnap.clear();
        for (uintptr_t node : TextureNodes(group))
        {
            uint64_t gpu = 0;
            if (Game::Read(node + 0x68 + 0x30, gpu) && gpu) s_textureSnap[node + 0x68] = gpu;
        }
    }

    void ReloadStaleTextures()
    {
        static auto load = [] {
            auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
            uint8_t* f = base + 0x737210;
            static const uint8_t kHead[] = {0x40, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xA0, 0x48, 0x81, 0xEC, 0x60, 0x01};
            const bool ok = !memcmp(f, kHead, sizeof kHead);
            if (!ok) Log("packs: texture loader not found (GUI / item textures may stay stale)");
            using Fn = void*(__fastcall*)(uintptr_t group, uintptr_t* out, uintptr_t location);
            return ok ? reinterpret_cast<Fn>(f) : nullptr;
        }();
        if (s_textureSnap.empty() || !load) return;
        const ULONGLONG start = GetTickCount64();
        uintptr_t group = 0;
        int reloaded = 0;
        for (uintptr_t node : TextureNodes(group))
        {
            const uintptr_t pair = node + 0x68;
            uint64_t gpu = 0;
            int fs = -1;
            auto it = s_textureSnap.find(pair);
            if (it == s_textureSnap.end() || !Game::Read(pair + 0x30, gpu) || gpu != it->second || !Game::Read(node + 0x40, fs) || fs != 0) continue;
            if (ReadStd(node + 0x20).find('/') == std::string::npos) continue; // atlas.terrain etc: not files
            uintptr_t out = 0;
            load(group, &out, node + 0x20);
            ++reloaded;
        }
        s_textureSnap.clear();
        Log("packs: reloaded %d textures the pack reload skipped (%llu ms)", reloaded, GetTickCount64() - start);
    }

    // Debug: TexturePtrs (group list +0x30) whose pair is no longer a node of the group's map.
    void TextureProbe()
    {
        uintptr_t group = 0, list = 0;
        const std::vector<uintptr_t> nodes = TextureNodes(group);
        if (!group || !Game::Read(group + 0x30, list))
        {
            Log("packs: texture probe: no texture group");
            return;
        }
        std::unordered_map<uintptr_t, bool> pairs;
        for (uintptr_t node : nodes) pairs[node + 0x68] = true;
        int n = 0, stale = 0;
        for (uintptr_t node = 0, at = list; Game::Read(at, node) && node && node != list && n < 50000; at = node, ++n)
        {
            uintptr_t ptr = 0, pair = 0;
            if (!Game::Read(node + 0x10, ptr) || !ptr || !Game::Read(ptr + 8, pair)) continue;
            if (pair && !pairs.count(pair))
            {
                ++stale;
                Log("packs:   stale TexturePtr %p '%s'", reinterpret_cast<void*>(ptr), ReadStd(ptr + 0x10).c_str());
            }
        }
        Log("packs: texture group %p: %zu textures, %d pointers, %d stale", reinterpret_cast<void*>(group), nodes.size(), n, stale);
    }

    // The renderer's own handlers for the app being suspended (frees every chunk mesh) and resumed (starts a new grid).
    static void RestartChunks(uintptr_t lrp)
    {
        using Fn = void(__fastcall*)(uintptr_t self);
        void** vt = *reinterpret_cast<void***>(lrp);
        reinterpret_cast<Fn>(vt[4])(lrp);
        reinterpret_cast<Fn>(vt[5])(lrp);
    }

    bool RebuildChunks()
    {
        const uintptr_t lrp = LevelRendererPlayer();
        if (!lrp || GetCurrentThreadId() != State::presentThread) return false;
        // Like the game does after a block change: a chunk marked dirty keeps its mesh until the new one is ready.
        using SetDirtyFn = void(__fastcall*)(uintptr_t culler, const int* chunk, uint8_t a3, uint8_t a4);
        static const auto setDirty = reinterpret_cast<SetDirtyFn>(Modules::FindPattern("48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 4C 8B 91 D0 09 00 00"));
        int grid[6]; // lowest and highest chunk (x, y, z)
        if (!setDirty || !Game::Read(lrp + 0x4F0, grid)) return RestartChunks(lrp), true;
        for (int y = grid[1]; y <= grid[4]; ++y)
            for (int z = grid[2]; z <= grid[5]; ++z)
                for (int x = grid[0]; x <= grid[3]; ++x)
                {
                    const int chunk[3] = {x, y, z};
                    setDirty(lrp + 0x698, chunk, 0, 0);
                }
        return true;
    }

    bool RebuildWorld()
    {
        ReloadStaleTextures();
        ClearItemCaches();
        const uintptr_t lrp = LevelRendererPlayer();
        if (!lrp) return false;
        Log("packs: rebuilding world meshes and item icons");
        RestartChunks(lrp); // the old meshes point into the old atlas

        static void (*clearItemTextures)() = [] {
            auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
            uint8_t* f = base + 0x1094DD0;
            static const uint8_t kHead[] = {0x48, 0x83, 0xEC, 0x28, 0xE8};
            const bool ok = !memcmp(f, kHead, sizeof kHead) && f[9] == 0x48 && f[10] == 0x8B && f[11] == 0x0D &&
                            f + 16 + *reinterpret_cast<int32_t*>(f + 12) == base + 0x1922C58;
            if (!ok) Log("packs: item texture table teardown not found (icons may stay stale)");
            return ok ? reinterpret_cast<void (*)()>(f) : nullptr;
        }();
        if (clearItemTextures) clearItemTextures();
        return true;
    }

    // A screen pushed on top and popped again re-binds the screens below it (HUD item slots, an open
    // inventory's item icons keep the old atlas until then; leaving the window does the same, since the
    // game pauses). SceneFactory::createPauseScreen 0x1403BFB50 (factory = game +0x278) pushes the pause
    // screen over any screen; MinecraftGame vtable[25] @0x140132250 (game, bool) = the Esc / back
    // handler: with a non-HUD screen on top (top screen vtable +0x150 true) it passes "back" to it, so
    // the pause screen resumes. Top screen = last shared_ptr of the scene stack vector: *(game +0xB0) +8,
    // minus 0x10. The pop only happens when the top screen is the pushed one, so an open screen
    // (inventory, chat, pause) is never closed.
    namespace
    {
        uintptr_t s_bounceBelow = 0; // top screen before the push

        using BackFn = bool(__fastcall*)(uintptr_t game, bool);
        BackFn BackHandler(uintptr_t game)
        {
            auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
            void** vt = nullptr;
            return game && Game::Read(game, vt) && vt == s_gameVTable && vt[25] == base + 0x132250 ? reinterpret_cast<BackFn>(vt[25]) : nullptr;
        }
        using PushPauseFn = void(__fastcall*)(uintptr_t factory);
        PushPauseFn PushPause()
        {
            auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
            uint8_t* f = base + 0x3BFB50;
            static const uint8_t kHead[] = {0x4C, 0x8B, 0xDC, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0x49, 0xC7, 0x43, 0xD8, 0xFE, 0xFF, 0xFF, 0xFF};
            return !memcmp(f, kHead, sizeof kHead) ? reinterpret_cast<PushPauseFn>(f) : nullptr;
        }
        uintptr_t TopScreen(uintptr_t game)
        {
            uintptr_t stack = 0, end = 0, top = 0;
            void** vt = nullptr;
            return Game::Read(game + 0xB0, stack) && stack && Game::Read(stack + 8, end) && end && Game::Read(end - 0x10, top) && top &&
                           Game::Read(top, vt) && vt
                       ? top
                       : 0;
        }
        int TopScreenIsHud(uintptr_t game) // 1 HUD, 0 another screen, -1 unknown
        {
            const uintptr_t top = TopScreen(game);
            if (!top) return -1;
            using Fn = bool(__fastcall*)(uintptr_t);
            return reinterpret_cast<Fn>((*reinterpret_cast<void***>(top))[0x150 / 8])(top) ? 0 : 1;
        }
    }

    bool PauseBounceBegin()
    {
        const uintptr_t game = MinecraftGame();
        const PushPauseFn push = PushPause();
        uintptr_t factory = 0;
        s_bounceBelow = TopScreen(game);
        if (!push || !BackHandler(game) || !s_bounceBelow || !LevelRendererPlayer() || !Game::Read(game + 0x278, factory) || !factory) return false;
        push(factory);
        Log("packs: pause screen pushed (re-bind; HUD below: %d)", TopScreenIsHud(game));
        return true;
    }

    void PauseBounceEnd()
    {
        const uintptr_t game = MinecraftGame();
        const BackFn back = BackHandler(game);
        const uintptr_t top = TopScreen(game);
        if (!back || !top || top == s_bounceBelow || TopScreenIsHud(game) != 0) // pause screen never came up (or already gone)
        {
            Log("packs: pause screen not on top, nothing to pop");
            return;
        }
        back(game, false);
        Log("packs: pause screen popped");
    }

    bool Reload()
    {
        const uintptr_t game = MinecraftGame();
        uintptr_t rpm = 0;
        if (!fnReload || !game || !Game::Read(game + 0x1F0, rpm) || !rpm) return false;
        Log("packs: reloading resources (game %p, rpm %p)", reinterpret_cast<void*>(game), reinterpret_cast<void*>(rpm));
        fnReload(reinterpret_cast<void*>(game), reinterpret_cast<void*>(rpm), false, nullptr);
        return true;
    }
}
