// Options -> two KeyboardRemappingLayouts -> vector<Keymapping> (+8): name std::string ("key.forward"), vector<int> codes +0x20,
// 0x40 each. Codes are virtual keys, 0 = not bound; mouse buttons are button - 100: 1 left, 2 right, 3 middle, 5 and 6 the sides.
#include "gamekeys.h"
#include "game.h"
#include "menu.h"
#include "offsets.h"
#include "options.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    using namespace GameKeys;

    constexpr const char* kNames[kCount] = {"key.forward", "key.left", "key.back", "key.right", "key.jump", "key.sneak", "key.sprint"};
    constexpr uintptr_t kMappings = 8, kMappingSize = 0x40, kCodes = 0x20;
    Keys s_keys[kCount] = {{{'W'}}, {{'A'}}, {{'S'}}, {{'D'}}, {{VK_SPACE}}, {{VK_SHIFT}}, {{VK_CONTROL}}};
#ifdef CLAWZ_DEV
    uintptr_t s_debugOptions = 0;
    bool s_debugFull = false;
#endif

    int ToVk(int code)
    {
        switch (code)
        {
        case -99: return VK_LBUTTON;
        case -98: return VK_RBUTTON;
        case -97: return VK_MBUTTON;
        case -95: return VK_XBUTTON1;
        case -94: return VK_XBUTTON2;
        }
        return code > 0 && code < 256 ? code : 0;
    }

    void Read(uintptr_t options, bool full)
    {
        uintptr_t layouts = 0, layout = 0, range[2] = {};
        if (!Game::Read(options + Off::kOptionsKeyboards, layouts) || !layouts || !Game::Read(layouts + (full ? 16 : 0), layout) || !layout) return;
        if (!Game::Read(layout + kMappings, range) || range[1] <= range[0] || range[1] - range[0] > 512 * kMappingSize) return;
        for (uintptr_t at = range[0]; at + kMappingSize <= range[1]; at += kMappingSize)
        {
            const std::string name = Game::ReadString(at);
            const auto found = std::find(std::begin(kNames), std::end(kNames), name);
            uintptr_t codes[2] = {};
            if (found == std::end(kNames) || !Game::Read(at + kCodes, codes) || codes[1] < codes[0] || codes[1] - codes[0] > 64) continue;
            Keys keys;
            int n = 0, code = 0;
            bool whole = true;
            for (uintptr_t p = codes[0]; p < codes[1] && n < 4; p += 4)
            {
                whole &= Game::Read(p, code);
                if (const int vk = ToVk(code)) keys.vk[n++] = vk;
            }
            const size_t action = found - std::begin(kNames);
#ifdef CLAWZ_DEV
            static bool s_seen[kCount] = {};
            if (whole && s_keys[action] == keys && !s_seen[action]) Log("gamekeys: %s = %d, the default", name.c_str(), keys.vk[0]);
            s_seen[action] = true;
#endif
            if (!whole || s_keys[action] == keys) continue;
            s_keys[action] = keys;
#ifdef CLAWZ_DEV
            Log("gamekeys: %s = %d %d", name.c_str(), keys.vk[0], keys.vk[1]);
#endif
        }
    }

    void Refresh()
    {
        static ULONGLONG s_next = 0;
        const ULONGLONG now = GetTickCount64();
        if (now < s_next) return;
        s_next = now + 100;
#ifdef CLAWZ_DEV
        if (s_debugOptions) return Read(s_debugOptions, s_debugFull);
#endif
        const uintptr_t options = reinterpret_cast<uintptr_t>(GameOptions::Object());
        if (!options) return;
        bool full = false;
        if (const bool* option = GameOptions::Bool(GameOptions::kFullKeyboard)) Game::Read(reinterpret_cast<uintptr_t>(option), full);
        Read(options, full);
    }
}

const GameKeys::Keys& GameKeys::Get(Action action)
{
    Refresh();
    return s_keys[action];
}

#ifdef CLAWZ_DEV
void GameKeys::DebugLayout(const char* text)
{
    struct Mapping
    {
        std::string name;
        std::vector<int> codes;
        uint64_t rest = 0;
    };
    static_assert(sizeof(Mapping) == kMappingSize);
    struct Layout
    {
        void* vtable = nullptr;
        std::vector<Mapping> mappings;
    };
    static Layout s_layouts[2];
    static void* s_shared[4] = {&s_layouts[0], nullptr, &s_layouts[1], nullptr};
    static std::vector<char> s_options(Off::kOptionsKeyboards + 64);
    s_debugFull = text[0] == '1';
    auto& mappings = s_layouts[s_debugFull].mappings;
    mappings.clear();
    for (const char* p = strchr(text, ';'); p; p = strchr(p + 1, ';'))
    {
        const char* eq = strchr(p, '=');
        if (!eq) break;
        Mapping m{"key." + std::string(p + 1, eq)};
        for (const char* c = eq; c && (!strchr(p + 1, ';') || c < strchr(p + 1, ';')); c = strchr(c + 1, ',')) m.codes.push_back(atoi(c + 1));
        mappings.push_back(m);
    }
    *reinterpret_cast<void**>(s_options.data() + Off::kOptionsKeyboards) = s_shared;
    s_debugOptions = reinterpret_cast<uintptr_t>(s_options.data());
}
#endif
