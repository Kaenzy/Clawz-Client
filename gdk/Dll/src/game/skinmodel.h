#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// A player skin with its 3D model, for the menu previews and the Tab List faces. A skin is a texture plus a
// geometry: classic skins use the standard player boxes; Character Creator skins, "4D" skins and server costumes
// bring their own (SerializedSkinImpl mGeometryData, Bedrock geometry JSON kept as a Json::Value).
struct SkinModel
{
    // Model space: pixels, y up, feet at 0, the player 32 tall and facing +z, the right arm at -x.
    struct Quad
    {
        float p[4][3]; // top left, top right, bottom right, bottom left seen from outside
        float uv[4][2]; // 0..1
        int bone;
        bool oneSided; // of a flat box: its two sides lie on each other, only the one facing the viewer is drawn
    };
    struct Bone
    {
        std::string name; // lower case
        int parent = -1;
        float pivot[3]{}, rotation[3]{}; // degrees, in the file's convention
    };
    std::vector<Bone> bones;
    std::vector<Quad> quads;
    float face[4] = {8 / 64.f, 8 / 64.f, 16 / 64.f, 16 / 64.f}; // front of the head in the texture (u0 v0 u1 v1)
    float hat[4] = {};                                         // same of the layer over it, empty = none
    float faceSize = 0.f, hatSize = 0.f;                       // their areas, 0 = the geometry has none

    static std::shared_ptr<const SkinModel> Classic(bool slim, bool legacy); // legacy = 64 x 32 texture
};

namespace Game
{
    struct SkinImage
    {
        std::string id, geometry;  // skin id, name of its geometry
        std::string rgba;
        unsigned width = 0, height = 0;               // of rgba, with a Character Creator skin's face below the texture
        unsigned textureWidth = 0, textureHeight = 0; // of the skin's own texture (rgba's top left)
        std::shared_ptr<const SkinModel> model; // never null when read
        bool custom = false;                    // its own geometry
    };
    // Reads a skin (SerializedSkinImpl). The pointers are only read, every read is guarded.
    bool ReadSkin(uintptr_t impl, SkinImage& out);
    uintptr_t PlayerSkin(uintptr_t player); // impl of a player's skin, 0 = none
    uintptr_t LocalSkin(); // impl of the local player's skin, 0 = none
    // Cheap identity of a skin (id, texture buffer): changes when the player gets another one.
    std::string SkinKey(uintptr_t impl);
    std::string JsonText(uintptr_t value); // a Json::Value of the game as text
    void DumpSkin(uintptr_t impl, const std::wstring& path); // the geometry as JSON text (dev builds)
}
