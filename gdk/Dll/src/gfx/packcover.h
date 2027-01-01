#pragma once
#include <d3d11.h>

// Keeps the last finished picture of the game on the screen while a resource pack loads: until the textures are
// uploaded and the chunks have their new meshes, the game itself draws magenta blocks and garbled text.
namespace PackCover
{
    void Begin();  // game thread: hold the next frame
    bool Held();   // ... it is held (or could not be), the reload may start
    void End();    // fade it out
    bool Active();

    // Present thread
    void Render(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, ID3D11RenderTargetView* target); // before the client's own UI
    void Label();  // "Applying resource pack", between NewFrame and Render of ImGui
}
