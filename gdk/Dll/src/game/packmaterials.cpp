// ClientBlockPipeline materials retain compact UVs from level creation.
// Resolve the *current* block components by texture name on each atlas change.
// Never keep pointers to game objects between frames or recreate server models.
#include "common.h"
#if CLAWZ_PACK_SWITCH && !defined(CLAWZ_HOST)
#include <unordered_set>

namespace PackMaterials
{
    namespace
    {
        uintptr_t Ptr(uintptr_t object, uintptr_t offset = 0)
        {
            uintptr_t value = 0;
            return object && Game::Read(object + offset, value) ? value : 0;
        }

        struct Range
        {
            uintptr_t first = 0, end = 0;
            bool Read(uintptr_t address, size_t stride, size_t limit)
            {
                return address && Game::Read(address, *this) && first && end >= first &&
                       (end - first) % stride == 0 && end - first <= stride * limit;
            }
        };

        // Component storage has parallel sorted id and pointer arrays.
        uintptr_t Component(uintptr_t storage, uint16_t id)
        {
            Range ids, objects;
            if (!ids.Read(storage, 2, 1024) || !objects.Read(storage + 24, 8, 1024) ||
                objects.end - objects.first != 4 * (ids.end - ids.first)) return 0;
            uintptr_t lo = 0, hi = (ids.end - ids.first) / 2;
            while (lo < hi)
            {
                const auto mid = (lo + hi) / 2;
                uint16_t key = 0;
                if (!Game::Read(ids.first + mid * 2, key)) return 0;
                if (key == id) return Ptr(objects.first, mid * 8);
                if (key < id) lo = mid + 1;
                else hi = mid;
            }
            return 0;
        }

        // Material::Material copies xyxy, weight and the terrain texture index.
        // Leave the two padding bytes, render layer and material flags alone.
        struct Coordinates { float weight, bounds[4]; };
        struct MaterialUV { float bounds[4], weight; uint16_t index; };
        static_assert(sizeof(MaterialUV) == 24 && offsetof(MaterialUV, index) == 20);

        struct Refresh
        {
            std::unordered_map<std::string, uintptr_t> rows;
            std::unordered_set<uintptr_t> owned, visited;
            size_t updated = 0, matched = 0;

            void Bind(uintptr_t component)
            {
                const auto head = Ptr(component, 8);
                auto node = Ptr(head);
                for (unsigned i = 0; node && node != head && i < 1024; ++i, node = Ptr(node))
                {
                    const auto material = Ptr(node, Off::kInstanceMaterial);
                    if (!owned.contains(material) || !visited.insert(material).second ||
                        Ptr(material) != Game::Base() + Off::kBlockMaterialVtable) continue;
                    auto row = rows.find(Game::ReadString(node + Off::kInstanceTexture));
                    if (row == rows.end()) continue;
                    Range src, dst;
                    if (!src.Read(row->second, Off::kTextureUVSize, 4096) ||
                        !dst.Read(material + Off::kMaterialUVs, sizeof(MaterialUV), 4096) ||
                        (src.end - src.first) / Off::kTextureUVSize != (dst.end - dst.first) / sizeof(MaterialUV)) continue;
                    ++matched;
                    for (auto s = src.first, d = dst.first; s < src.end; s += Off::kTextureUVSize, d += sizeof(MaterialUV))
                    {
                        Coordinates coords{};
                        MaterialUV old{}, uv{};
                        if (!Game::Read(s, coords) || !Game::Read(s + Off::kTextureUVIndex, uv.index) ||
                            !Game::Read(d, old)) continue;
                        memcpy(uv.bounds, coords.bounds, sizeof(uv.bounds));
                        uv.weight = coords.weight;
                        constexpr size_t bytes = offsetof(MaterialUV, index) + sizeof(uint16_t);
                        if (memcmp(&uv, &old, bytes) && Game::Write(reinterpret_cast<void*>(d), &uv, bytes)) ++updated;
                    }
                }
            }
        };
    }

    void Rebind(uintptr_t game, uintptr_t level)
    {
        const auto items = Ptr(Ptr(game, Off::kTerrainAtlas), Off::kAtlasItems);
        const auto repo = Ptr(Ptr(game, Off::kSchematics), Off::kMaterials);
        const auto registry = Ptr(level, Off::kBlockRegistry);
        const auto head = Ptr(registry), list = Ptr(items, 8);
        Range materials;
        uint16_t model = 0, instance = 0;
        if (!head || !list || !materials.Read(repo, 16, 131072) || materials.first == materials.end ||
            !Game::Read(Game::Base() + Off::kBlockModelId, model) ||
            !Game::Read(Game::Base() + Off::kBlockMaterialId, instance) || model == instance) return;
        Refresh refresh;
        for (auto i = materials.first; i < materials.end; i += 16)
            if (const auto material = Ptr(i)) refresh.owned.insert(material);
        const auto count = Ptr(items, 16);
        if (!count || count > 131072) return;
        auto node = Ptr(list);
        for (size_t i = 0; i < count && node && node != list; ++i, node = Ptr(node))
        {
            Range rows;
            if (!rows.Read(node + Off::kAtlasRows, 24, 4096) || rows.first == rows.end) continue;
            auto key = Game::ReadString(node + 16);
            if (!key.empty()) refresh.rows.emplace(std::move(key), rows.first);
        }
        if (node != list || refresh.rows.empty()) return;
        const auto types = Ptr(registry, 8);
        if (!types || types > 65536) return;
        std::vector<uintptr_t> todo{Ptr(head, 8)};
        size_t seen = 0;
        while (!todo.empty() && seen < types)
        {
            auto n = todo.back();
            todo.pop_back();
            if (!n || n == head) continue;
            ++seen;
            todo.push_back(Ptr(n));
            todo.push_back(Ptr(n, 16));
            const auto type = Ptr(n, Off::kRegistryType);
            if (!type) continue;
            const auto components = type + Off::kTypeComponents;
            refresh.Bind(Ptr(Component(components, model), 16));
            if (auto c = Component(components, instance)) refresh.Bind(c + 8);
            Range states;
            if (!states.Read(type + Off::kBlockStates, 8, 65536)) continue;
            for (auto i = states.first; i < states.end; i += 8)
                if (auto state = Ptr(i))
                    if (auto c = Component(state + 8, instance)) refresh.Bind(c + 8);
        }
        Log("packs: resolved %zu/%zu custom block materials, updated %zu UVs",
            refresh.matched, refresh.visited.size(), refresh.updated);
    }
}
#endif