// Game access for the GDK versions (see game.h). No RTTI for game classes: vtables were found from the lambda RTTI of
// their member functions, the rest by probing a running game (research.cpp). What moves between versions: offsets.h.
#include "game.h"
#include "ecs.h"
#include "offsets.h"
#include "menu.h"
#include "MinHook.h"
#include "paths.h"
#include "servertext.h"
#include "sigs.h"
#include "world.h"
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <windows.h>
#include <atomic>
#include <cstring>
#include <vector>

#ifndef CLAWZ_HOST
namespace PackRefresh { void Tick(); void Poll(); }
#endif

namespace
{
    using namespace Off;

    struct Image { uint8_t* base; size_t size; };
    Image CodeSection()
    {
        static Image img = [] {
            auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
            auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
            auto sec = IMAGE_FIRST_SECTION(nt);
            for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
                if (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) return Image{base + sec->VirtualAddress, sec->Misc.VirtualSize};
            return Image{base, 0};
        }();
        return img;
    }

    uintptr_t s_base;
    std::atomic<uintptr_t> s_clientInstance = 0;
    uintptr_t s_localPlayer = 0; // render thread, refreshed in Frame()

    using FrameFn = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
    FrameFn oClientFrame;
    std::atomic<void (*)()> s_gameThread[8];
    uintptr_t hkClientFrame(uintptr_t self, uintptr_t a, uintptr_t b, uintptr_t c)
    {
        s_clientInstance = self - kFrameThis; // captures it
        for (auto& f : s_gameThread)
            if (void (*fn)() = f) fn();
#ifndef CLAWZ_HOST
        PackRefresh::Tick();
#endif
        return oClientFrame(self, a, b, c);
    }

    std::atomic<unsigned long> s_clientTickThread = 0;
    using SubTickFn = void(__fastcall*)(void* level);
    SubTickFn oSubTick;
    void __fastcall hkSubTick(void* level)
    {
        s_clientTickThread = GetCurrentThreadId();
        oSubTick(level);
        World::LevelTicked(level);
        ServerText::Tick();
    }

    bool HasVtable(uintptr_t object, uintptr_t rva)
    {
        uintptr_t vt = 0;
        return object && Game::Read(object, vt) && vt == s_base + rva;
    }

    uintptr_t ResolveLocalPlayer()
    {
        const uintptr_t ci = s_clientInstance;
        if (!HasVtable(ci, kClientInstanceVtable)) return 0;
        using GetFn = uintptr_t (*)(uintptr_t);
        const auto get = reinterpret_cast<GetFn>((*reinterpret_cast<void***>(ci))[kGetLocalPlayer]);
        uintptr_t player = 0;
        __try
        {
            player = get(ci);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
        return HasVtable(player, kLocalPlayerVtable) ? player : 0;
    }

    template <class T>
    bool Component(uintptr_t actor, uintptr_t slot, T& out)
    {
        uintptr_t comp = 0;
        return actor && Game::Read(actor + slot, comp) && comp && Game::Read(comp, out);
    }

    // The game briefly zeroes the rotation component while rewriting it (seen ~every 1-2 s from the
    // render thread): pitch, yaw and both previous values all exactly 0 = keep the last real reading.
    bool Rotation(uintptr_t actor, float& pitch, float& yaw)
    {
        static uintptr_t s_actor;
        static float s_last[2];
        float rot[4];
        if (!Component(actor, kRotation, rot)) return false;
        if (rot[0] == 0.f && rot[1] == 0.f && rot[2] == 0.f && rot[3] == 0.f && s_actor == actor)
            rot[0] = s_last[0], rot[1] = s_last[1];
        s_actor = actor, s_last[0] = rot[0], s_last[1] = rot[1];
        pitch = rot[0], yaw = rot[1];
        return true;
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

    namespace
    {
        std::vector<int> Parse(const char* sig)
        {
            std::vector<int> pat;
            for (const char* p = sig; *p;)
            {
                if (*p == ' ') { ++p; continue; }
                if (*p == '?') { pat.push_back(-1); while (*p == '?') ++p; continue; }
                pat.push_back(static_cast<int>(strtoul(p, const_cast<char**>(&p), 16)));
            }
            return pat;
        }

        bool MatchesAt(const uint8_t* at, const char* sig)
        {
            const Image img = CodeSection();
            const std::vector<int> pat = Parse(sig);
            if (at < img.base || at + pat.size() > img.base + img.size) return false;
            for (size_t j = 0; j < pat.size(); ++j)
                if (pat[j] >= 0 && at[j] != pat[j]) return false;
            return true;
        }

        std::mutex s_sigMutex;
        std::map<std::string, uintptr_t> s_sigCache; // name -> match RVA
        bool s_sigCacheLoaded = false;

        std::wstring SigCachePath() { return Paths::DirW() + L"sigs.cache"; }

        void LoadSigCache()
        {
            s_sigCacheLoaded = true;
            FILE* f = _wfopen(SigCachePath().c_str(), L"r");
            if (!f) return;
            char name[160];
            unsigned long long rva;
            while (fscanf_s(f, "%159s %llx", name, static_cast<unsigned>(sizeof name), &rva) == 2) s_sigCache[name] = rva;
            fclose(f);
        }

        void SaveSigCache()
        {
            FILE* f = _wfopen(SigCachePath().c_str(), L"w");
            if (!f) return;
            for (auto& [name, rva] : s_sigCache) fprintf(f, "%s %llx\n", name.c_str(), rva);
            fclose(f);
        }
    }

    // The code section is ~240 MB: memchr for the first fixed byte, then compare the rest.
    uint8_t* Find(const char* sig)
    {
        const std::vector<int> pat = Parse(sig);
        size_t lead = 0;
        while (lead < pat.size() && pat[lead] < 0) ++lead;
        if (lead == pat.size()) return nullptr;
        const Image img = CodeSection();
        uint8_t* p = img.base + lead;
        uint8_t* const end = img.base + img.size - (pat.size() - lead);
        while (p < end && (p = static_cast<uint8_t*>(memchr(p, pat[lead], end - p))))
        {
            uint8_t* start = p - lead;
            size_t j = 0;
            while (j < pat.size() && (pat[j] < 0 || start[j] == pat[j])) ++j;
            if (j == pat.size()) return start;
            ++p;
        }
        return nullptr;
    }

    std::vector<uint8_t*> FindAll(const char* sig)
    {
        std::vector<uint8_t*> out;
        const std::vector<int> pat = Parse(sig);
        size_t lead = 0;
        while (lead < pat.size() && pat[lead] < 0) ++lead;
        if (lead == pat.size()) return out;
        const Image img = CodeSection();
        uint8_t* p = img.base + lead;
        uint8_t* const end = img.base + img.size - (pat.size() - lead);
        while (p < end && (p = static_cast<uint8_t*>(memchr(p, pat[lead], end - p))))
        {
            uint8_t* start = p - lead;
            size_t j = 0;
            while (j < pat.size() && (pat[j] < 0 || start[j] == pat[j])) ++j;
            if (j == pat.size()) out.push_back(start);
            ++p;
        }
        return out;
    }

    uint8_t* Sig(const char* name, const char* pattern, int rel)
    {
        std::lock_guard lock(s_sigMutex);
        if (!s_sigCacheLoaded) LoadSigCache();
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        uint8_t* match = nullptr;
        if (auto it = s_sigCache.find(name); it != s_sigCache.end() && MatchesAt(reinterpret_cast<uint8_t*>(base + it->second), pattern))
            match = reinterpret_cast<uint8_t*>(base + it->second);
        if (!match)
        {
            match = Find(pattern);
            if (match)
            {
                s_sigCache[name] = reinterpret_cast<uintptr_t>(match) - base;
                SaveSigCache();
            }
        }
        uint8_t* result = match && rel >= 0 ? Rel32(match + rel) : match;
        Log("sig: %s %s (rva %llx)", name, result ? "ok" : "NOT FOUND", result ? static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(result) - base) : 0ull);
        return result;
    }

    uintptr_t Base() { return s_base; }

    void Init()
    {
        s_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
#ifdef CLAWZ_HOST
        return;
#endif
        void* frame = reinterpret_cast<void**>(s_base + kFrameVtable)[kFrameSlot];
        const bool ok = MH_CreateHook(frame, &hkClientFrame, reinterpret_cast<void**>(&oClientFrame)) == MH_OK && MH_EnableHook(frame) == MH_OK;
        Log("game: ClientInstance frame hook (slot %d) %s", kFrameSlot, ok ? "ok" : "FAILED");
        if (uint8_t* subTick = Sigs::Resolve(Sigs::ClientLevelSubTick))
            if (MH_CreateHook(subTick, &hkSubTick, reinterpret_cast<void**>(&oSubTick)) == MH_OK) MH_EnableHook(subTick);
    }

    void OnGameThread(void (*fn)())
    {
        for (auto& f : s_gameThread)
            if (void (*none)() = nullptr; f.compare_exchange_strong(none, fn)) return;
        Log("game: no room for another frame callback");
    }

    void Shutdown() {}

    void Frame()
    {
        const uintptr_t player = ResolveLocalPlayer();
        if (player != s_localPlayer) Log("game: local player %p", reinterpret_cast<void*>(player));
        s_localPlayer = player;
#ifndef CLAWZ_HOST
        PackRefresh::Poll();
#endif
    }

    unsigned long ClientTickThread() { return s_clientTickThread; }

    uintptr_t ClientInstance() { return HasVtable(s_clientInstance, kClientInstanceVtable) ? s_clientInstance.load() : 0; }
    uintptr_t LocalPlayer() { return s_localPlayer; }

    bool PlayerPosition(Vec3& pos, float& yaw)
    {
        float pitch;
        return Component(s_localPlayer, kStateVector, pos) && Rotation(s_localPlayer, pitch, yaw);
    }

    bool PlayerRotation(float& yaw, float& pitch)
    {
        return Rotation(s_localPlayer, pitch, yaw);
    }

    bool PlayerVelocity(Vec3& v)
    {
        uintptr_t comp = 0;
        return s_localPlayer && Read(s_localPlayer + kStateVector, comp) && comp && Read(comp + 0x18, v);
    }

    std::string ReadString(uintptr_t address)
    {
        struct Raw
        {
            union { char buf[16]; const char* ptr; };
            size_t size, cap;
        } raw{};
        if (!address || !Read(address, raw) || raw.size > 4096) return {};
        if (raw.cap < 16) return std::string(raw.buf, std::min<size_t>(raw.size, 15));
        std::string out(raw.size, char(0));
        return Read(raw.ptr, out.data(), raw.size) ? out : std::string();
    }

    bool Health(uintptr_t actor, float& hp, float& maxHp)
    {
        __try
        {
            const auto* attrs = TryGet<AttributesComponent>(actor);
            if (!attrs) return false;
            uintptr_t v[5]{}; // ids begin/end/cap, instances begin/end
            if (!Read(reinterpret_cast<const void*>(attrs), v, sizeof v) || !v[0] || !v[3]) return false;
            const size_t n = (v[1] - v[0]) / 4;
            if (!n || n > 256 || (v[4] - v[3]) % n) return false;
            const size_t stride = (v[4] - v[3]) / n; // 0x88 in 1.26.51
            for (size_t i = 0; i < n; ++i)
            {
                uint32_t id = 0;
                if (!Read(v[0] + i * 4, id) || id != 7) continue;
                float mv[2]{};
                if (!Read(reinterpret_cast<const void*>(v[3] + i * stride + 0x78), mv, sizeof mv)) return false;
                maxHp = mv[0], hp = mv[1];
                return true;
            }
            return false;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    int HurtTime(uintptr_t actor)
    {
        const auto* type = TryGet<ActorTypeComponent>(actor);
        int id = 0, hurt = 0;
        uintptr_t timer = 0;
        if (!type || !Read(&type->type, &id, sizeof id) || !(id & kActorMobBit)) return 0;
        return Read(actor + kHurtTimer, timer) && timer && Read(timer, hurt) ? hurt : 0;
    }

    int Dimension(uintptr_t actor)
    {
        uintptr_t dim = 0;
        int id = -1;
        return actor && Read(actor + kDimension, dim) && dim && Read(dim + 0x1A0, id) && id >= 0 ? id : -1;
    }

    using GetNameTagFn = const void*(__fastcall*)(uintptr_t);
    const void* SafeNameTag(GetNameTagFn fn, uintptr_t actor)
    {
        __try
        {
            return fn(actor);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return nullptr;
        }
    }

    bool EntityName(uintptr_t actor, char* out, size_t size)
    {
        static const auto getNameTag = reinterpret_cast<GetNameTagFn>(Sigs::Resolve(Sigs::ActorGetNameTag));
        out[0] = 0;
        if (!actor || !getNameTag) return false;
        const void* tag = SafeNameTag(getNameTag, actor);
        if (!tag) return false;
        const std::string s = ReadString(reinterpret_cast<uintptr_t>(tag));
        snprintf(out, size, "%s", s.c_str());
        return out[0] != 0;
    }

    bool PlayerUsername(uintptr_t player, char* out, size_t size)
    {
        out[0] = 0;
        if (!player) return false;
        const std::string s = ReadString(player + kPlayerName);
        snprintf(out, size, "%s", s.c_str());
        return out[0] != 0;
    }

    void PlayerListNames(uintptr_t level, std::vector<std::string>& out)
    {
        out.clear();
        uintptr_t map = 0, head = 0;
        size_t count = 0;
        if (!level || !Read(level + 0x4E0, map) || !map || !Read(map + 8, head) || !Read(map + 0x10, count) || !head || count > 1000) return;
        uintptr_t node = 0;
        Read(head, node);
        for (size_t i = 0; i < count && node && node != head; ++i)
        {
            // node: next +0, prev +8, UUID +0x10, PlayerListEntry +0x20 (name +0x18)
            std::string name = ReadString(node + 0x20 + 0x18);
            if (!name.empty()) out.push_back(std::move(name));
            if (!Read(node, node)) break;
        }
    }

    // `name` as a whole word in a tag, ignoring case and § codes.
    static bool TagHasName(const char* tag, const std::string& name)
    {
        std::string plain;
        for (const unsigned char* c = reinterpret_cast<const unsigned char*>(tag); *c;)
        {
            if (c[0] == 0xC2 && c[1] == 0xA7) { c += c[2] ? 3 : 2; continue; }
            plain += static_cast<char>(tolower(*c++));
        }
        std::string lower;
        for (const unsigned char ch : name) lower += static_cast<char>(tolower(ch));
        auto word = [](char ch) { return isalnum(static_cast<unsigned char>(ch)) || ch == '_'; };
        for (size_t at = plain.find(lower); at != std::string::npos; at = plain.find(lower, at + 1))
            if ((!at || !word(plain[at - 1])) && (at + lower.size() >= plain.size() || !word(plain[at + lower.size()]))) return true;
        return false;
    }

    bool RealPlayer(uintptr_t player)
    {
        // The list changes rarely: refresh it at most twice a second.
        static std::vector<std::string> names;
        static ULONGLONG last = 0;
        static uintptr_t lastLevel = 0;
        const uintptr_t level = World::Level();
        if (GetTickCount64() - last > 500 || level != lastLevel)
        {
            PlayerListNames(level, names);
            last = GetTickCount64(), lastLevel = level;
        }
        char user[64];
        if (PlayerUsername(player, user, sizeof user))
            for (const std::string& n : names)
                if (!_stricmp(n.c_str(), user)) return true;
        // Some servers leave the account field different from the list: their name tag holds the listed name.
        char tag[256];
        if (!EntityName(player, tag, sizeof tag)) return false;
        for (const std::string& n : names)
            if (TagHasName(tag, n)) return true;
        return false;
    }

    int PlayerList(ListedPlayer* out, int max)
    {
        const uintptr_t level = World::Level();
        uintptr_t map = 0, head = 0, node = 0;
        size_t count = 0;
        if (!level || !Read(level + 0x4E0, map) || !map || !Read(map + 8, head) || !Read(map + 0x10, count) || !head || count > 4096) return 0;
        Read(head, node);
        int n = 0;
        for (size_t i = 0; i < count && n < max && node && node != head; ++i)
        {
            // node: next +0, prev +8, UUID +0x10, PlayerListEntry +0x20 (name +0x18, skin impl kEntrySkin)
            ListedPlayer& p = out[n];
            const uintptr_t entry = node + 0x20;
            if (Read(node + 0x10, p.uuid))
            {
                p.name = ReadString(entry + 0x18);
                p.skinImpl = 0, p.skinData = 0, p.skinRef = entry + kEntrySkin, p.actorId = 0;
                Read(entry, p.actorId);
                if (Read(entry + kEntrySkin, p.skinImpl) && p.skinImpl) Read(p.skinImpl + kSkinData, p.skinData);
                if (!p.name.empty()) ++n;
            }
            if (!Read(node, node)) break;
        }
        return n;
    }

    // Calls into the game for item data, guarded (stale pointers from the render thread's point of view).
    uintptr_t SafeGetItem(uintptr_t container, int slot)
    {
        __try
        {
            using GetItemFn = uintptr_t(__fastcall*)(uintptr_t, int);
            const auto fn = reinterpret_cast<GetItemFn>((*reinterpret_cast<void***>(container))[7]);
            return fn(container, slot);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
    }
    int SafeMaxDamage(uintptr_t item)
    {
        __try
        {
            using MaxDamageFn = int(__fastcall*)(uintptr_t);
            return reinterpret_cast<MaxDamageFn>((*reinterpret_cast<void***>(item))[kItemMaxDamage])(item);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
    }
    using DamageFn = short(__fastcall*)(uintptr_t);
    DamageFn DamageValueFn()
    {
        static const auto fn = reinterpret_cast<DamageFn>(Sigs::Resolve(Sigs::ItemDamageValue));
        return fn;
    }
    int SafeDamage(uintptr_t stack)
    {
        const DamageFn fn = DamageValueFn();
        if (!fn) return 0;
        __try
        {
            return fn(stack);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
    }

    std::string ItemName(uintptr_t item)
    {
#if CLAWZ_STRING_VARIANT // std::string or a string view {text, length}; the kind follows
        uint8_t kind = 0;
        struct { uintptr_t text; size_t size; } view{};
        if (Read(item + kItemName + 0x20, kind) && kind == 1)
        {
            if (!Read(item + kItemName, view) || !view.text || view.size > 4096) return {};
            std::string out(view.size, char(0));
            return Read(reinterpret_cast<const void*>(view.text), out.data(), view.size) ? out : std::string();
        }
#endif
        return ReadString(item + kItemName);
    }

    bool ReadStack(uintptr_t itemStack, Stack& out)
    {
        out = {};
        uintptr_t itemRef = 0, item = 0;
        uint8_t countValid[2]{};
        int16_t aux = 0;
        if (!itemStack || !Read(itemStack + 8, itemRef) || !itemRef || !Read(itemRef, item) || !item) return false;
        if (!Read(itemStack + 0x22, countValid) || !countValid[1] || !countValid[0]) return false;
        Read(itemStack + 0x20, aux);
        const std::string id = ItemName(item);
        if (id.empty()) return false;
        snprintf(out.name, sizeof out.name, "%s", id.c_str());
        out.aux = aux, out.count = countValid[0];
        uintptr_t block = 0;
        out.block = Read(itemStack + 0x18, block) && block;
        out.maxDamage = SafeMaxDamage(item);
        if (out.maxDamage > 0) out.damage = SafeDamage(itemStack);
        return true;
    }

    // Servers put hats and lobby items in the armor slots: only real armor counts.
    static bool IsArmorItem(const char* id)
    {
        if (!strncmp(id, "minecraft:", 10)) id += 10;
        if (strchr(id, ':')) return false;
        if (!strcmp(id, "elytra") || !strcmp(id, "turtle_helmet")) return true;
        static const char* kMaterials[] = {"leather_", "chainmail_", "iron_", "golden_", "gold_", "copper_", "diamond_", "netherite_"};
        static const char* kPieces[] = {"helmet", "chestplate", "leggings", "boots"};
        for (const char* material : kMaterials)
        {
            const size_t n = strlen(material);
            if (strncmp(id, material, n)) continue;
            for (const char* piece : kPieces)
                if (!strcmp(id + n, piece)) return true;
        }
        return false;
    }

    bool PlayerArmor(ArmorPiece out[4])
    {
        const uintptr_t p = s_localPlayer;
        if (!p) return false;
        uintptr_t armor = 0;
        __try
        {
            const auto* eq = TryGet<ActorEquipmentComponent>(p);
            if (!eq || !Read(reinterpret_cast<uintptr_t>(eq) + 8, armor)) return false;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
        if (!armor) return false;
        for (int i = 0; i < 4; ++i)
        {
            out[i] = {};
            Stack st;
            if (!ReadStack(SafeGetItem(armor, i), st) || !IsArmorItem(st.name)) continue;
            out[i].present = true;
            snprintf(out[i].id, sizeof out[i].id, "%s", st.name);
            // Display name from the id: "diamond_helmet" -> "Diamond Helmet"
            snprintf(out[i].name, sizeof out[i].name, "%s", st.name);
            for (char* c = out[i].name; *c; ++c)
                if (*c == '_') *c = ' ';
                else if (c == out[i].name || c[-1] == ' ') *c = static_cast<char>(toupper(static_cast<unsigned char>(*c)));
            out[i].damage = st.damage, out[i].maxDamage = st.maxDamage;
        }
        return true;
    }

    static uintptr_t PlayerContainer(int* selected)
    {
        uintptr_t inv = 0, container = 0;
        if (!s_localPlayer || !Read(s_localPlayer + kInventory, inv) || !inv || !Read(inv + 0xB8, container)) return 0;
        if (selected && !Read(inv + 0x10, *selected)) return 0;
        return container;
    }

    int SelectedSlot()
    {
        int selected = -1;
        return PlayerContainer(&selected) && selected >= 0 && selected < 9 ? selected : -1;
    }

    int Inventory(Stack* out, int max)
    {
        const uintptr_t container = PlayerContainer(nullptr);
        if (!container) return 0;
        int n = 0;
        for (int slot = 0; slot < 36 && n < max; ++slot)
            if (ReadStack(SafeGetItem(container, slot), out[n])) ++n;
        return n;
    }

    bool HeldStack(Stack& out)
    {
        int selected = 0;
        const uintptr_t container = PlayerContainer(&selected);
        return container && selected >= 0 && selected < 9 && ReadStack(SafeGetItem(container, selected), out);
    }

    bool HeldItem(char* id, size_t size)
    {
        Stack st;
        if (!HeldStack(st)) return false;
        snprintf(id, size, "%s", st.name);
        return true;
    }
}
