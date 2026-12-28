#pragma once
#include <d3d11.h>
struct ID3D12Device;
struct ID3D12Resource;
struct ID3D12CommandList;
struct ID3D12CommandQueue;
struct ID3D11On12Device;

namespace Depth12
{
    void Install(ID3D12Device* device); // before MH_EnableHook: reads the command list vtable from a throwaway list
    void UiProbe(int frames);           // clawz.page uiprobe
    void Probe(int frames);             // clawz.page depthprobe: logs the depth resources for a number of frames
    // Present thread: the world depth for this frame (R24 unorm, with anti-aliasing multisampled), or null; hand: the hand's own, or null. ReleaseFrame before the frame is flushed.
    ID3D11ShaderResourceView* Acquire(ID3D11On12Device* on12, ID3D11Device* device, UINT width, UINT height, ID3D11ShaderResourceView*& hand);
    void ReleaseFrame(ID3D11On12Device* on12);
    void Shutdown();
    void AddBackBuffer(ID3D12Resource* back);
    void ClearBackBuffers();
    void BatchLog(int lines); // clawz.page batchlog
    // The world pass: `pass` runs on a copy of the finished world (no UI yet; same size and format as the back
    // buffer), and what it leaves there is what the game then draws its UI on. `needed` is asked first; false =
    // the frame is left alone. Both run on the Present thread, inside the game's submit.
    using NeededFn = bool (*)();
    using WorldPassFn = void (*)(ID3D11Texture2D* world);
    void SetWorldPass(ID3D11On12Device* on12, ID3D11Device* device, ID3D11DeviceContext* context, NeededFn needed, WorldPassFn pass);
    void WantWorld(bool want); // every Present: whether the world pass is on
    void WorldStats();         // clawz.page blurstats: frames with / without the pass since the last call
    // The game's ExecuteCommandLists: runs the lists through `execute`, with the world pass between the list
    // that finishes the world's image and the ones that put it on the back buffer and draw the UI.
    using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
    void Execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists, UINT backIndex, ExecuteFn execute);
    void Forget(UINT count, ID3D12CommandList* const* lists); // lists submitted elsewhere
    void CheckFrame(ID3D11Texture2D* frame); // every Present, before anything of ours: is the pass visible? If not, the next try
    void RetryWorldPass(); // start over if it does
    bool WorldPassFails(); // no place in the frame where the pass is visible: blur the finished frame
}
