#pragma once
#include "imgui.h"

// One owner for the game's fog shader constants (PerFrameConstants FOG_CONTROL = start/end as
// fractions of the render distance, FOG_COLOR = rgba). The game writes them through each constant's
// data pointer (+0x40) every frame; while anything wants to change them that pointer is redirected to
// a scratch copy (the game's wish) and the real slot gets the result. Modules state what they want
// during OnFrame; Apply() (end of Modules::Frame) combines it, and unrequested overrides are undone.
// (The Fog module's own distance fog is a post pass, gfx/post.*; here it only sets the color.)
namespace FogControl
{
    void NoFog(int mode);          // No Render: 0 = off, 1 = remove the fog, 2 = reduce it
    void CustomColor(ImVec4 rgb);  // Fog module (wins over SkyColor)
    void SkyColor(ImVec4 rgb);     // Skybox: the sky's horizon color
    bool GameUnderwater();         // the game pulls the fog close this frame (water, lava)
    bool GameColor(float* rgba);   // the fog color the game wants this frame
    void Apply();
    void Release(); // unload: give the game its pointers back
}
