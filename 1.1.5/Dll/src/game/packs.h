#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Resource packs: the installed packs (LocalState\games\com.mojang\resource_packs and
// development_resource_packs), the active global list (minecraftpe\global_resource_packs.json, highest
// priority first) and applying a new list while the game runs (see packs.cpp).
namespace Packs
{
    struct Info
    {
        std::string uuid;    // manifest header uuid, lower case
        std::string name;    // display name, formatting codes removed
        std::string desc;    // manifest description, formatting codes removed
        std::wstring dir;    // pack folder, with trailing backslash
        int version[3] = {0, 0, 0};
        int priority = -1;   // position in the active list (0 = top), -1 = not active
    };

    void Init();

    // Installed packs: active ones first in priority order, then the rest by name. Cached for a few
    // seconds (render thread).
    const std::vector<Info>& Installed(bool refresh = false);

    // Writes the global pack list (highest priority first) and has the game load it, which reloads all
    // resources. Render thread only. False when the game hooks are missing or there is no game yet.
    bool Apply(const std::vector<const Info*>& active);
    bool CanApply();
    bool Applying(); // true while Apply runs the game's reload (other reloads: joining / leaving a world)

    // Small file / manifest helpers (shared with the Skybox module).
    std::string ReadText(const std::wstring& path);
    std::string JsonString(const std::string& json, const char* key, size_t from = 0, size_t* end = nullptr);
    std::string CleanName(const std::string& raw); // drops section-sign color codes, fixes Windows-1252

    void Probe();  // debug: log MinecraftGame / ResourcePackManager pointers
    uintptr_t LevelRendererPlayer(); // 0 when not in a world
    void TextureProbe(); // debug: log TexturePtrs that no longer point at their texture
    void SnapshotTextures(); // before a pack reload: remember each texture's GPU handle (RebuildWorld reloads the unchanged ones)
    bool RebuildWorld(); // re-tessellate every chunk (after an atlas change); render thread, in a world
    bool RebuildChunks(); // only the chunk meshes, each stays until its new one is ready (light changes); render thread, in a world
    bool PauseBounceBegin(); // push the pause screen over the top screen (re-binds the screens below); false = not done
    void PauseBounceEnd();   // pop it again (a few frames later; only if it is still on top)
    bool Reload(); // debug: run the game's full resource reload with the current packs
}
