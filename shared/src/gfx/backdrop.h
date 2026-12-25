#pragma once
#include <d3d11.h>

// Frosted-glass backdrop for the menu: blurs the finished frame (game + HUD) before the client UI
// is drawn over it. Quarter-resolution separable gaussian, blended in by `strength` (0..1).
namespace Backdrop
{
    void Apply(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backBuffer, ID3D11RenderTargetView* target, float strength);
    void Release();
}
