#pragma once
#include <d3d11.h>
#include "imgui.h"
#include <cstdint>
#include <string>
#include <vector>

// Item icons from the game's own resource pack (data\resource_packs\vanilla\textures\items\<name>.png
// or .tga), loaded once into D3D textures for ImGui. 16 px pixel art: wrap the images in
// PixelArt()/Smooth() so they are point-sampled instead of blurred.
namespace Icons
{
    void Init(ID3D11Device* device, ID3D11DeviceContext* context);
    void Release();

    // Texture for an item by its internal name ("iron_helmet"); 0 when there is no file.
    ImTextureID Item(const char* name);
    // Any texture under data\resource_packs by path without extension ("vanilla/textures/entity/steve").
    ImTextureID Texture(const char* path);
    // A pack texture plus its RGBA pixels (up to 512 px, not scaled), e.g. the font pages
    // ("vanilla/font/default8"); 0 when missing. The texture stays cached under the path.
    ImTextureID PackImage(const char* path, std::vector<uint8_t>& rgba, unsigned& w, unsigned& h);
    // Any image file by full path without extension (.png / .tga), cached under `key` (up to 1024 px).
    ImTextureID File(const char* key, const std::wstring& pathNoExt);
    // Texture from RGBA pixels kept under `key` (replaces the previous one with that key).
    ImTextureID FromPixels(const char* key, const uint8_t* rgba, unsigned w, unsigned h);
    bool SavePng(const std::wstring& path, const uint8_t* rgba, unsigned w, unsigned h);
    void Forget(const char* key); // release a FromPixels texture (after the frame that last drew it)

    void PixelArt(ImDrawList* dl); // following images: nearest-neighbour sampling
    void Smooth(ImDrawList* dl);   // back to ImGui's normal render state
}
