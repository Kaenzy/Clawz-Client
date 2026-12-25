// Offsets (Minecraft Windows 10 Edition 1.1.5.0), from the decompiled save/render code:
//   GameRenderer +0x1430 -> ClientInstance, ClientInstance +0x58 -> local player (bobHurt/getFov).
//   Entity: Pos +0x88/+0x8C/+0x90, Rotation yaw +0xBC / pitch +0xB8 (Entity::saveWithoutId).
//   Mob: 4 armor ItemInstances at +0xF68, 0x50 bytes each (Mob "Armor" save).
//   ItemInstance: count +0x00 (u8), aux/damage +0x02 (i16), valid +0x04, Item* +0x10.
//   Item: id +0x36, name std::string +0x58, max damage +0x7A (Item / ArmorItem constructors).
#include "game.h"
#include "menu.h"
#include "modules.h"
#include <windows.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <string>

namespace
{
    std::atomic<void*> s_renderer = nullptr;
    void* s_healthAttribute = nullptr; // SharedAttributes::HEALTH
    void** s_localPlayerVTable = nullptr;
    void** s_clientSkinVTable = nullptr;
    uint8_t** s_optionsHeader = nullptr;

    struct Image
    {
        uint8_t* base;
        size_t size;
    };
    Image MainImage()
    {
        auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
        return {base, nt->OptionalHeader.SizeOfImage};
    }

    // MSVC std::string: 16-byte SSO buffer, size at +0x10, capacity at +0x18.
    bool ReadStdString(uintptr_t at, char* out, size_t outSize)
    {
        uint64_t size = 0, cap = 0;
        if (!Game::Read(at + 0x10, size) || !Game::Read(at + 0x18, cap) || size >= 256) return false;
        uintptr_t data = at;
        if (cap >= 16 && !Game::Read(at, data)) return false;
        size_t n = size < outSize - 1 ? static_cast<size_t>(size) : outSize - 1;
        if (!Game::Read(reinterpret_cast<const void*>(data), out, n)) return false;
        out[n] = 0;
        return true;
    }

    // "diamond_chestplate" / "chestplateDiamond" -> "Diamond Chestplate" / "Chestplate Diamond"
    void Prettify(char* s)
    {
        char out[64];
        size_t n = 0;
        bool start = true;
        for (const char* c = s; *c && n < sizeof out - 2; ++c)
        {
            if (*c == '_' || *c == '.') { if (n && out[n - 1] != ' ') out[n++] = ' '; start = true; continue; }
            if (isupper(static_cast<unsigned char>(*c)) && n && out[n - 1] != ' ') out[n++] = ' ', start = true;
            out[n++] = start ? static_cast<char>(toupper(static_cast<unsigned char>(*c))) : *c;
            start = false;
        }
        out[n] = 0;
        strcpy_s(s, 48, out);
    }
}

namespace Game
{
    bool Read(const void* src, void* dst, size_t size)
    {
        __try
        {
            memcpy(dst, src, size);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool Write(void* dst, const void* src, size_t size)
    {
        __try
        {
            memcpy(dst, src, size);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    void** FindVTable(const char* rttiName)
    {
        Image img = MainImage();
        const size_t len = strlen(rttiName) + 1;
        uint8_t* end = img.base + img.size;
        for (uint8_t* p = img.base; p + len < end; ++p)
        {
            if (*p != '.' || memcmp(p, rttiName, len) != 0) continue;
            // TypeDescriptor = name - 16. Complete object locator: signature 1, offset 0 (primary vtable),
            // +12 type descriptor RVA, +20 self RVA. vtable[-1] holds the COL address.
            DWORD tdRva = static_cast<DWORD>(p - 16 - img.base);
            for (uint8_t* c = img.base; c + 24 < end; c += 4)
            {
                auto col = reinterpret_cast<DWORD*>(c);
                if (col[0] != 1 || col[1] != 0 || col[3] != tdRva || col[5] != static_cast<DWORD>(c - img.base)) continue;
                uint64_t colVa = reinterpret_cast<uint64_t>(c);
                for (uint8_t* v = img.base; v + 16 < end; v += 8)
                    if (*reinterpret_cast<uint64_t*>(v) == colVa) return reinterpret_cast<void**>(v + 8);
            }
        }
        return nullptr;
    }

    // Shader constant buffers (mce): the registry global (loaded by PerFrameConstants' init at +0x20)
    // points to a vector of 0x78-byte buffer entries: CPU copy vector<u8> at +0x30, constants
    // vector<ShaderConstant*> at +0x18, name std::string at +0x48. ShaderConstant: name +0x08,
    // byte offset in the buffer +0x2C, float count +0x30, data pointer (into the CPU copy) +0x40.
    namespace
    {
        uintptr_t ShaderConstantEntry(const char* bufferName, const char* constantName, bool strict);
    }

    uintptr_t FindShaderConstant(const char* bufferName, const char* constantName) { return ShaderConstantEntry(bufferName, constantName, true); }

    uint32_t ShaderConstantOffset(const char* bufferName, const char* constantName)
    {
        const uintptr_t sc = ShaderConstantEntry(bufferName, constantName, false);
        uint32_t offset = ~0u;
        return sc && Read(sc + 0x2C, offset) ? offset : ~0u;
    }

    namespace
    {
    uintptr_t ShaderConstantEntry(const char* bufferName, const char* constantName, bool strict)
    {
        static uint8_t** registry = [] {
            uint8_t* init = Modules::FindPattern(
                "48 8B C4 55 48 8B EC 48 83 EC 60 48 89 58 10 48 8D 15 ?? ?? ?? ?? 48 89 70 18 33 F6 48 89 78 20 48 8B 3D");
            return init ? reinterpret_cast<uint8_t**>(init + 0x20 + 7 + *reinterpret_cast<int32_t*>(init + 0x23)) : nullptr;
        }();
        uintptr_t vec = 0, begin = 0, end = 0;
        if (!registry || !Read(reinterpret_cast<uintptr_t>(registry), vec) || !vec || !Read(vec, begin) || !Read(vec + 8, end))
            return 0;
        for (uintptr_t e = begin; e < end && e - begin < 0x78 * 64; e += 0x78)
        {
            char name[64];
            if (!ReadStdString(e + 0x48, name, sizeof name) || strcmp(name, bufferName) != 0) continue;
            uintptr_t cb = 0, ce = 0, cpu = 0;
            Read(e + 0x18, cb);
            Read(e + 0x20, ce);
            Read(e + 0x30, cpu);
            for (uintptr_t c = cb; c < ce; c += 8)
            {
                uintptr_t sc = 0, data = 0;
                uint32_t offset = 0;
                char cname[64];
                if (!Read(c, sc) || !ReadStdString(sc + 8, cname, sizeof cname) || strcmp(cname, constantName) != 0) continue;
                // Sanity: the data pointer must point at its slot in the buffer's CPU copy.
                if (strict && (!Read(sc + 0x2C, offset) || !Read(sc + 0x40, data) || data != cpu + offset)) return 0;
                return sc;
            }
        }
        return 0;
    }
    }

    void Init()
    {
        s_localPlayerVTable = FindVTable(".?AVLocalPlayer@@");
        Log("game: LocalPlayer vtable %p", s_localPlayerVTable);
        s_clientSkinVTable = FindVTable(".?AVClientSkinInfoData@@");
        // Heart HUD: getAttribute(mob, &SharedAttributes::HEALTH) -> AttributeInstance (max +0x80, value +0x84).
        if (uint8_t* site = Modules::FindPattern("89 54 24 44 48 8D 15 ?? ?? ?? ?? FF 90 80 07 00 00 69 CF 27 C6 04 00"))
            s_healthAttribute = site + 11 + *reinterpret_cast<int32_t*>(site + 7);
        Log("game: health attribute %p", s_healthAttribute);
    }

    void SetOptionsMap(uint8_t** headerGlobal) { s_optionsHeader = headerGlobal; }

    // Mirrors the game's own std::map<OptionID, Option*> lookup (see GameRenderer::getFov):
    // node: left +0x00, parent +0x08, right +0x10, isNil +0x19, key +0x20, value +0x28.
    uint8_t* FindOption(int id)
    {
        uint8_t* header = nullptr;
        if (!s_optionsHeader || !Read(reinterpret_cast<uintptr_t>(s_optionsHeader), header) || !header) return nullptr;
        uint8_t* result = header;
        uint8_t* node = nullptr;
        if (!Read(reinterpret_cast<uintptr_t>(header) + 8, node)) return nullptr;
        for (int guard = 0; guard < 64; ++guard)
        {
            char nil = 1;
            if (!Read(reinterpret_cast<uintptr_t>(node) + 0x19, nil) || nil) break;
            int key = 0;
            Read(reinterpret_cast<uintptr_t>(node) + 0x20, key);
            if (key < id) Read(reinterpret_cast<uintptr_t>(node) + 0x10, node);
            else
            {
                result = node;
                Read(reinterpret_cast<uintptr_t>(node), node);
            }
        }
        int key = 0;
        if (result == header || !Read(reinterpret_cast<uintptr_t>(result) + 0x20, key) || key != id) return nullptr;
        uint8_t* option = nullptr;
        Read(reinterpret_cast<uintptr_t>(result) + 0x28, option);
        return option;
    }

    void SetGameRenderer(void* renderer) { s_renderer = renderer; }
    uintptr_t GameRendererPtr() { return reinterpret_cast<uintptr_t>(s_renderer.load()); }

    uintptr_t LocalPlayer()
    {
        uintptr_t renderer = reinterpret_cast<uintptr_t>(s_renderer.load()), client = 0, player = 0;
        if (!renderer || !Read(renderer + 0x1430, client) || !client || !Read(client + 0x58, player) || !player) return 0;
        void** vtable = nullptr;
        if (!Read(player, vtable) || vtable != s_localPlayerVTable) return 0; // only trust a real LocalPlayer
        return player;
    }

    bool PlayerPosition(Vec3& pos, float& yaw)
    {
        uintptr_t p = LocalPlayer();
        return p && Read(p + 0x88, pos) && Read(p + 0xBC, yaw);
    }

    bool PlayerRotation(float& yaw, float& pitch)
    {
        uintptr_t p = LocalPlayer();
        return p && Read(p + 0xBC, yaw) && Read(p + 0xB8, pitch);
    }

    bool PlayerArmor(ArmorPiece out[4])
    {
        uintptr_t p = LocalPlayer();
        if (!p) return false;
        for (int i = 0; i < 4; ++i)
        {
            ArmorPiece& a = out[i];
            a = {};
            uintptr_t item = p + 0xF68 + i * 0x50, itemDef = 0;
            uint8_t count = 0, valid = 0;
            int16_t aux = 0, maxDamage = 0;
            if (!Read(item, count) || !Read(item + 2, aux) || !Read(item + 4, valid) || !Read(item + 0x10, itemDef)) continue;
            if (!valid || !count || !itemDef) continue;
            a.present = true;
            if (!ReadStdString(itemDef + 0x58, a.name, sizeof a.name)) strcpy_s(a.name, "Armor");
            strcpy_s(a.id, a.name);
            Prettify(a.name);
            Read(itemDef + 0x7A, maxDamage);
            a.maxDamage = maxDamage > 0 ? maxDamage : 0;
            a.damage = aux;
        }
        return true;
    }

    // LocalPlayer +0x1450 = PlayerInventoryProxy: selected slot +0x10, container id +0x68 (0x7B = the
    // UI's fixed container, skipped), Inventory* +0x70 (getItem = vtable +0x18, linked slots vector
    // +0xD8/+0xE0 maps hotbar -> inventory slot).
    bool HeldStack(Stack& out)
    {
        const uintptr_t p = LocalPlayer();
        uintptr_t proxy = 0, inv = 0, begin = 0, end = 0, vt = 0;
        int slot = -1;
        uint8_t container = 0;
        if (!p || !Read(p + 0x1450, proxy) || !proxy || !Read(proxy + 0x68, container) || container == 0x7B || !Read(proxy + 0x10, slot) ||
            !Read(proxy + 0x70, inv) || !inv || !Read(inv, vt) || !vt || slot < 0 || slot > 64)
            return false;
        if (Read(inv + 0xD8, begin) && Read(inv + 0xE0, end) && end > begin && static_cast<size_t>(slot) < (end - begin) / 4)
            Read(begin + slot * 4, slot);
        using GetItemFn = uintptr_t(__fastcall*)(uintptr_t, int);
        uintptr_t fn = 0, item = 0, def = 0;
        if (!Read(vt + 0x18, fn) || !fn) return false;
        __try { item = reinterpret_cast<GetItemFn>(fn)(inv, slot); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        uint8_t count = 0, valid = 0;
        int16_t aux = 0, itemId = 0;
        if (!item || !Read(item, count) || !Read(item + 2, aux) || !Read(item + 4, valid) || !Read(item + 0x10, def) || !valid || !count ||
            !def || !Read(def + 0x36, itemId))
            return false;
        out.id = itemId;
        out.aux = aux;
        out.count = count;
        return ReadStdString(def + 0x58, out.name, sizeof out.name);
    }

    bool HeldItem(char* id, size_t size)
    {
        Stack s;
        if (!HeldStack(s)) return false;
        strncpy_s(id, size, s.name, _TRUNCATE);
        return true;
    }

    // PlayerInventoryProxy (LocalPlayer +0x1450) +0x70 = Inventory: ItemInstance vector (0x50 each)
    // at +0xB8/+0xC0. getItem (vtable +0x18 @0x140A5E950) maps the first (linked-slot count, +0xD8
    // vector of ints) indices to the hotbar links and indexes the vector for the rest; the vector's
    // first linked-count entries mirror the hotbar (verified: same stacks twice), so they're skipped.
    int Inventory(Stack* out, int max)
    {
        const uintptr_t p = LocalPlayer();
        uintptr_t proxy = 0, inv = 0, begin = 0, end = 0;
        if (!p || !Read(p + 0x1450, proxy) || !proxy || !Read(proxy + 0x70, inv) || !inv || !Read(inv + 0xB8, begin) ||
            !Read(inv + 0xC0, end) || end < begin || (end - begin) / 0x50 > 256)
            return 0;
        uintptr_t lb = 0, le = 0;
        if (Read(inv + 0xD8, lb) && Read(inv + 0xE0, le) && le > lb && (le - lb) / 4 <= 16) begin += (le - lb) / 4 * 0x50;
        int n = 0;
        for (uintptr_t it = begin; it < end && n < max; it += 0x50)
        {
            uint8_t count = 0, valid = 0;
            int16_t aux = 0, id = 0;
            uintptr_t def = 0;
            if (!Read(it, count) || !Read(it + 2, aux) || !Read(it + 4, valid) || !Read(it + 0x10, def) || !valid || !count || !def ||
                !Read(def + 0x36, id))
                continue;
            Stack& s = out[n];
            s.id = id;
            s.aux = aux;
            s.count = count;
            if (!ReadStdString(def + 0x58, s.name, sizeof s.name)) s.name[0] = 0;
            ++n;
        }
        return n;
    }

    // Level +0x380 = unordered_map<UUID, PlayerListEntry> (list head +8, size +0x10). Node: next +0,
    // key UUID +0x10, entry +0x20 = PlayerListEntry (0x70, as in PlayerListPacket: unique id +0,
    // UUID +8, name std::string +0x18, skin id std::string +0x38, skin pixels vector<u8> +0x58; the
    // handler 0x14047E6A0 passes +0x38/+0x58 to the player's skin setter).
    int PlayerList(ListedPlayer* out, int max)
    {
        uintptr_t player = LocalPlayer(), level = 0, head = 0, size = 0, node = 0;
        if (!player || !Read(player + 0x58, level) || !level || !Read(level + 0x380 + 8, head) || !head || !Read(level + 0x380 + 0x10, size) ||
            size > 4096 || !Read(head, node))
            return 0;
        int n = 0;
        for (size_t i = 0; node && node != head && i < size && n < max; ++i)
        {
            ListedPlayer& e = out[n];
            uint64_t check[2] = {};
            if (!Read(node + 0x10, e.uuid) || !Read(node + 0x28, check)) break;
            if (check[0] == e.uuid[0] && check[1] == e.uuid[1]) // entry where expected
            {
                if (!ReadStdString(node + 0x38, e.name, sizeof e.name)) e.name[0] = 0;
                uintptr_t b = 0, end = 0;
                e.skin = 0, e.skinSize = 0;
                if (Read(node + 0x78, b) && Read(node + 0x80, end) && b && (end - b == 64 * 32 * 4 || end - b == 64 * 64 * 4))
                    e.skin = b, e.skinSize = end - b;
                ++n;
            }
            if (!Read(node, node)) break;
        }
        return n;
    }

    bool PlayerUuid(uintptr_t player, uint64_t uuid[2]) { return player && Read(reinterpret_cast<const void*>(player + 0x1380), uuid, 16); }

    int Players(uintptr_t* out, int max)
    {
        uintptr_t player = LocalPlayer(), level = 0, begin = 0, end = 0;
        if (!player || !Read(player + 0x58, level) || !level || !Read(level + 0x30, begin) || !Read(level + 0x38, end)) return 0;
        int n = 0;
        for (uintptr_t it = begin; it < end && n < max && it - begin < 8 * 512; it += 8)
        {
            uintptr_t p = 0;
            if (Read(it, p) && p) out[n++] = p;
        }
        return n;
    }

    int InPlayerList(uintptr_t player)
    {
        // Level +0x380 = unordered_map<UUID, PlayerListEntry> (PlayerListPacket handler 0x14047E6A0):
        // list head +8, size +0x10; node next +0, key (UUID) +0x10. Player UUID = +0x1380 (the
        // handler's find-player lambda 0x140BA9040).
        uintptr_t level = 0, head = 0, size = 0;
        uint64_t id[2] = {};
        if (!player || !Read(player + 0x58, level) || !level || !Read(level + 0x380 + 8, head) || !head ||
            !Read(level + 0x380 + 0x10, size) || !Read(player + 0x1380, id))
            return -1;
        if (size == 0 || size > 4096) return -1;
        uintptr_t n = 0;
        if (!Read(head, n)) return -1;
        for (size_t i = 0; n && n != head && i < size; ++i)
        {
            uint64_t key[2];
            if (!Read(n + 0x10, key)) return -1;
            if (key[0] == id[0] && key[1] == id[1]) return 1;
            if (!Read(n, n)) return -1;
        }
        return 0;
    }

    bool RealPlayer(uintptr_t player)
    {
        char name[64] = "";
        if (!PlayerUsername(player, name, sizeof name)) return false;
        return InPlayerList(player) != 0;
    }

    bool EntityName(uintptr_t entity, char* out, size_t size)
    {
        void** vtable = nullptr;
        if (!entity || !Read(entity, vtable) || !vtable) return false;
        using NameFn = const void*(__fastcall*)(uintptr_t);
        auto fn = reinterpret_cast<NameFn>(vtable[0x178 / 8]);
        const void* name = fn(entity);
        return name && ReadStdString(reinterpret_cast<uintptr_t>(name), out, size);
    }

    bool PlayerUsername(uintptr_t player, char* out, size_t size)
    {
        return player && ReadStdString(player + 0x1258, out, size) && out[0];
    }

    bool Health(uintptr_t mob, float& current, float& max)
    {
        void** vtable = nullptr;
        if (!mob || !s_healthAttribute || !Read(mob, vtable) || !vtable) return false;
        using AttributeFn = uintptr_t(__fastcall*)(uintptr_t, void*);
        const uintptr_t attr = reinterpret_cast<AttributeFn>(vtable[0x780 / 8])(mob, s_healthAttribute);
        return attr && Read(attr + 0x84, current) && Read(attr + 0x80, max) && max > 0.f;
    }

    bool OnGround(uintptr_t entity)
    {
        uint8_t v = 0;
        return entity && Read(entity + 0x12E, v) && v;
    }

    // Status flags = int64 at +0x10 of synced-data item 0 (items: pointer vector at Entity +0xF0/+0xF8),
    // as isOnFire (bit 0) reads them. Bit 1 = sneaking.
    bool Sneaking(uintptr_t entity)
    {
        uintptr_t begin = 0, end = 0, item = 0;
        uint64_t flags = 0;
        return entity && Read(entity + 0xF0, begin) && Read(entity + 0xF8, end) && end > begin && Read(begin, item) && item &&
               Read(item + 0x10, flags) && (flags & 2);
    }

    int Dimension(uintptr_t player)
    {
        int d = 0;
        return player && Read(player + 0x1464, d) ? d : 0;
    }

    // MSVC std::string at `at` (data/inline buffer +0, size +0x10, capacity +0x18).
    bool ReadString(uintptr_t at, char* out, size_t outSize)
    {
        size_t size = 0, cap = 0;
        uintptr_t data = at;
        if (!Read(at + 0x10, size) || !Read(at + 0x18, cap) || cap < size || size >= outSize) return false;
        if (cap >= 16 && !Read(at, data)) return false;
        out[size] = 0;
        return Read(reinterpret_cast<const void*>(data), out, size);
    }

    // The player owns a ClientSkinInfoData (setSkin = vtable[1] @0x1404A6230): skin id std::string +0x50
    // ("Standard_CustomSlim", "<pack>_<name>"), geometry/name strings +0x10 / +0x30, and the skin
    // image at *(+0x78) + 0x40: pixels +0 (RGBA), width +0x20, height +0x24. Its offset inside the
    // player isn't known: found once by scanning for a pointer with that vtable.
    bool PlayerSkin(std::string& rgba, int& height, bool& slim)
    {
        static int s_offset = -1; // -2 = searched, not found
        const uintptr_t p = LocalPlayer();
        if (!p || !s_clientSkinVTable || s_offset == -2) return false;
        auto isSkin = [](uintptr_t obj) {
            void** vt = nullptr;
            return obj && Read(obj, vt) && vt == s_clientSkinVTable;
        };
        uintptr_t info = 0;
        if (s_offset < 0)
        {
            for (int off = 8; off < 0x3000 && s_offset < 0; off += 8)
                if (Read(p + off, info) && isSkin(info)) s_offset = off;
            Log("game: ClientSkinInfoData at LocalPlayer +0x%X", s_offset);
            if (s_offset < 0) { s_offset = -2; return false; }
        }
        if (!Read(p + s_offset, info) || !isSkin(info)) return false;
        uintptr_t holder = 0, image = 0, pixels = 0;
        int w = 0, h = 0;
        if (!Read(info + 0x78, holder) || !holder || !Read(holder + 0x40, image) || !image || !Read(image, pixels) || !pixels ||
            !Read(image + 0x20, w) || !Read(image + 0x24, h) || w != 64 || (h != 64 && h != 32))
            return false;
        rgba.resize(size_t(w) * h * 4);
        if (!Read(reinterpret_cast<const void*>(pixels), rgba.data(), rgba.size())) return false;
        height = h;
        char id[128] = {}, a[128] = {}, b[128] = {};
        ReadString(info + 0x50, id, sizeof id);
        ReadString(info + 0x10, a, sizeof a);
        ReadString(info + 0x30, b, sizeof b);
        slim = strstr(id, "Slim") || strstr(id, "Alex") || strstr(a, "Slim") || strstr(b, "Slim");
        static char s_logged[128];
        if (strcmp(s_logged, id))
        {
            strcpy_s(s_logged, id);
            Log("game: skin \"%s\" (%s / %s) %dx%d%s", id, a, b, w, h, slim ? " slim" : "");
        }
        return true;
    }
}
