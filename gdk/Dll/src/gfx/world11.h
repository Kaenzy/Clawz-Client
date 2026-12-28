#pragma once
#include <d3d11.h>

// The world pass (see depth12.h) for a game on its D3D11 renderer: effects on the finished world before the HUD is on it, and
// the world's depth. All on the game's render thread, inside its own calls.
namespace World11
{
    // `pass` gets the world's image, which can be multisampled, and leaves the context's state as it was; false = nothing to do this frame.
    using PassFn = bool (*)(ID3D11Texture2D* world);
    void Install(ID3D11Device* device, ID3D11DeviceContext* context, PassFn pass); // Present thread, once
    void EndFrame(bool want); // every Present, after everything of ours; want = blur is on
    void Forget();            // lets go of the game's images (before it resizes or replaces its swap chain)
    bool Fails();             // no place between world and HUD in the last frames: blur the finished frame
    // Depth of this frame's world, or null; hand: the hand's own, when the game cleared the image before drawing it.
    ID3D11ShaderResourceView* Depth(ID3D11ShaderResourceView*& hand);
    void Stats();             // clawz.page blurstats
    void Release();
}
