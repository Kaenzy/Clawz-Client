#pragma once
#include <d3d11.h>
#include <vector>

namespace ChunkCapture { struct Draw; }

// Per-vertex data Bedrock's chunk vertices lack (face normal, tangent, texture tile centre), computed once per
// chunk vertex buffer on the GPU and cached while the mesh is in use. Chunk meshes are quads of 4 consecutive
// vertices (shared quad index buffer 1 2 0 / 0 2 3), so each quad gives its own flat normal.
// Extras layout per vertex (12 bytes, vertex stream): normal snorm8x4 @0, tangent snorm8x4 @4 (w = handedness),
// mid texcoord unorm16x2 @8. Render thread only.
namespace ChunkMesh
{
    constexpr UINT kStride = 12;
    // The extras buffer for a chunk vertex buffer (stride 20), built on first use; null when unavailable.
    ID3D11Buffer* Extras(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* vb);
    // Called after Extras. The GPU mask accumulates the same points until the atlas changes.
    bool NewWaterRange(const ChunkCapture::Draw& draw, UINT64 atlasGeneration);
    void InvalidateMaterials();
    // Water / Translucent mean "possibly present". OnlyWater is a positive
    // proof for every quad, so unknown buffers still draw in both passes.
    enum Material : UINT { Water = 1, Translucent = 2, Unknown = Water | Translucent, OnlyWater = 4 };
    // One conservative flag per camera draw. Never waits for classification on the GPU.
    void Materials(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* mask,
                   ID3D11ShaderResourceView* ids, const std::vector<ChunkCapture::Draw>& draws, std::vector<UINT>& result);
    bool Holds(ID3D11Buffer* vb); // a cached entry has a reference on this chunk vertex buffer
    void EndFrame(); // drops meshes not used for a while
    void Release();
}
