// Block ids for shader packs (Iris mc_Entity) from the game's own block graphics: which atlas rectangles each
// block's faces use. BlockGraphics::mBlocks[256] @0x1418C9FF0 (blocks.json parser 0x140500890 stores the new
// BlockGraphics at [its block id byte +8]); per face a copy of the atlas item at +0x60 + face * 0x40
// (name std::string, int +0x20, vector<TextureUVCoordinateSet> +0x28/+0x30), set by 0x140505100 from
// TextureAtlas (global 0x1419220E0) lookups 0x1405DA970.
#include "blockids.h"
#include "game.h"
#include "modules.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <string>

void Log(const char* fmt, ...);

namespace
{
    uintptr_t Va(uintptr_t ghidraVa) { return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + (ghidraVa - 0x140000000); }
    const uintptr_t kBlockGraphics = Va(0x1418C9FF0);

    // Block::mBlocks[256]: the lea rsi in getBlockAndData's caller (same site as Block Overlay; matched from
    // +0x26 because that function's start is hooked).
    uintptr_t Blocks()
    {
        static uintptr_t blocks = [] {
            uint8_t* p = Modules::FindPattern("48 8B CB 48 8D 54 24 50 0F 28 F3 49 8B E8 E8 ?? ?? ?? ?? 0F B6 44 24 50 48 8D 35");
            return p ? reinterpret_cast<uintptr_t>(p + 0x1F + *reinterpret_cast<int32_t*>(p + 0x1B)) : uintptr_t(0);
        }();
        return blocks;
    }

    std::string ReadStdString(uintptr_t at)
    {
        uint64_t size = 0, cap = 0;
        if (!Game::Read(at + 0x10, size) || !Game::Read(at + 0x18, cap) || size > 256) return {};
        char buf[257] = {};
        uintptr_t data = at;
        if (cap > 15 && !Game::Read(at, data)) return {};
        if (!Game::Read(reinterpret_cast<const void*>(data), buf, (size_t)size)) return {};
        return std::string(buf, (size_t)size);
    }
}

namespace BlockIds
{
    std::vector<Rect> AtlasRects(const std::map<std::string, int>& ids, int* blocksNamed)
    {
        std::vector<Rect> out;
        int named = 0;
        for (int b = 0; b < 256 && Blocks(); ++b)
        {
            uintptr_t block = 0, bg = 0;
            if (!Game::Read(Blocks() + b * 8, block) || !block || !Game::Read(kBlockGraphics + b * 8, bg) || !bg) continue;
            const std::string name = ReadStdString(block + 0x30); // "tallgrass" (+0x10 = "tile.tallgrass")
            auto it = ids.find(name);
            if (name.empty() || it == ids.end()) continue;
            ++named;
            // Two-block plants: the top half's textures (path "..._top") may have their own id.
            auto upper = ids.find(name + ":half=upper");
            for (int face = 0; face < 6; ++face)
            {
                uintptr_t first = 0, last = 0;
                const uintptr_t item = bg + 0x60 + face * 0x40;
                if (!Game::Read(item + 0x28, first) || !Game::Read(item + 0x30, last) || !first || last <= first || last - first > 24 * 64) continue;
                for (uintptr_t v = first; v < last; v += 24) // variants (data values / biome tints): vector<TextureUVCoordinateSet>
                {
                    uintptr_t sb = 0, se = 0;
                    if (!Game::Read(v, sb) || !Game::Read(v + 8, se) || !sb || se <= sb || se - sb > 0x60 * 64) continue;
                    for (uintptr_t s = sb; s < se; s += 0x60) // weight, u0 v0 u1 v1, ..., path std::string +0x18
                    {
                        float f[5] = {};
                        if (!Game::Read(reinterpret_cast<const void*>(s), f, sizeof f)) continue;
                        Rect r{std::min(f[1], f[3]), std::min(f[2], f[4]), std::max(f[1], f[3]), std::max(f[2], f[4]), it->second};
                        if (!(r.u0 >= 0 && r.v0 >= 0 && r.u1 <= 1 && r.v1 <= 1 && r.u1 > r.u0 && r.v1 > r.v0)) continue;
                        if (upper != ids.end())
                        {
                            const std::string path = ReadStdString(s + 0x18);
                            if (path.size() >= 4 && path.compare(path.size() - 4, 4, "_top") == 0) r.id = upper->second;
                        }
                        out.push_back(r);
                    }
                }
            }
        }
        if (blocksNamed) *blocksNamed = named;
        return out;
    }

    void Dump(int id)
    {
        uintptr_t bg = 0;
        if (id < 0 || id > 255 || !Game::Read(kBlockGraphics + id * 8, bg) || !bg)
        {
            Log("bgdump: block %d has no graphics", id);
            return;
        }
        uint8_t blockId = 0;
        Game::Read(bg + 8, blockId);
        Log("bgdump: block %d graphics %p id byte %u, mBlocks %p", id, reinterpret_cast<void*>(bg), blockId, reinterpret_cast<void*>(Blocks()));
        uintptr_t block = 0;
        if (Blocks() && Game::Read(Blocks() + id * 8, block) && block)
            for (uintptr_t off = 0; off < 0x200; off += 8)
            {
                const std::string s = ReadStdString(block + off);
                bool text = s.size() >= 3;
                for (char ch : s) text = text && ch >= 0x20 && ch < 0x7F;
                if (text) Log("bgdump:   Block +0x%03X string \"%s\"", (unsigned)off, s.c_str());
            }
        // Strings anywhere in the first 0x480 bytes (names), then each face's item + UV vector.
        for (uintptr_t off = 0; off < 0x480; off += 8)
        {
            const std::string s = ReadStdString(bg + off);
            bool text = s.size() >= 3;
            for (char ch : s) text = text && ch >= 0x20 && ch < 0x7F;
            if (text) Log("bgdump:   +0x%03X string \"%s\"", (unsigned)off, s.c_str());
        }
        for (int face = 0; face < 6; ++face)
        {
            const uintptr_t item = bg + 0x60 + face * 0x40;
            uintptr_t first = 0, last = 0;
            int count = 0;
            Game::Read(item + 0x20, count);
            Game::Read(item + 0x28, first), Game::Read(item + 0x30, last);
            Log("bgdump:   face %d \"%s\" int %d vector %p..%p (%lld bytes)", face, ReadStdString(item).c_str(), count, reinterpret_cast<void*>(first),
                reinterpret_cast<void*>(last), (long long)(last - first));
            for (uintptr_t e = first; e && e < last && e < first + 24 * 3; e += 24)
            {
                uintptr_t b = 0, en = 0;
                Game::Read(e, b), Game::Read(e + 8, en);
                Log("bgdump:     variant %lld: inner %p..%p (%lld bytes)", (long long)((e - first) / 24), reinterpret_cast<void*>(b), reinterpret_cast<void*>(en),
                    (long long)(en - b));
                if (b && en > b)
                {
                    float f[20] = {};
                    Game::Read(reinterpret_cast<const void*>(b), f, sizeof f);
                    std::string line;
                    char t[24];
                    for (float v : f) snprintf(t, sizeof t, "%.4g ", v), line += t;
                    Log("bgdump:       floats: %s", line.c_str());
                    Log("bgdump:       +0x18 string \"%s\" +0x20 \"%s\"", ReadStdString(b + 0x18).c_str(), ReadStdString(b + 0x20).c_str());
                }
            }
        }
    }
}
