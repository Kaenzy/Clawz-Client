#pragma once
// MinecraftUIRenderContext's draw calls the client hooks (vtable slot, signature); checked by tools/verify.py (slots) and
// tools/enginetest.cpp (the real functions with these arguments). Coordinates are UI units.
#include "offsets.h"
#include <cstdint>

namespace UiDraw
{
    // Top matrix of one of the UI's matrix stacks: MinecraftUIRenderContext +0x10 = ScreenContext, +0x18 = matrix block with the
    // view, world and projection stacks (0x40 each: deque +8 map, +0x10 map size, +0x18 offset, +0x20 size; +0x38 changed).
    // Every draw (Mesh::_renderMesh) reads the world stack's top. The projection is taken over once, before the screens are
    // drawn: changing it while a screen renders does nothing. ScreenSetupCleanupHelper::setupForStandardUIDrawing writes it:
    // x scale [0] = 2 / width in UI units, x offset [12] = -1. `read(address, value&)`; nullptr when unreadable.
    constexpr int kWorldStack = 0x40, kProjectionStack = 0x80;
    template <class Read>
    float* StackTop(uintptr_t ctx, int stack, uint8_t*& changed, Read&& read)
    {
        uintptr_t screen = 0, block = 0, map = 0, mapSize = 0, off = 0, size = 0, top = 0;
        if (!read(ctx + 0x10, screen) || !screen || !read(screen + 0x18, block) || !block) return nullptr;
        const uintptr_t s = block + stack;
        if (!read(s + 8, map) || !read(s + 0x10, mapSize) || !read(s + 0x18, off) || !read(s + 0x20, size)) return nullptr;
        if (!map || !size || !mapSize || (mapSize & (mapSize - 1))) return nullptr;
        if (!read(map + ((off + size - 1) & (mapSize - 1)) * 8, top) || !top) return nullptr;
        changed = reinterpret_cast<uint8_t*>(s + 0x38);
        return reinterpret_cast<float*>(top);
    }
    // Everything drawn with this world matrix (and those pushed on top of it) gets k times wider, from the left edge.
    inline void Widen(float* world, float k)
    {
        for (int i = 0; i < 16; i += 4) world[i] *= k; // x row
    }

    constexpr int kDrawText = Off::kUiDrawText, kDrawImage = Off::kUiDrawImage, kDrawNineslice = Off::kUiDrawNineslice, kScissor = Off::kUiScissor;
    // Both image calls (a nine-slice image = several pieces) only add to this queue, which flushImages draws.
    constexpr int kImageQueue = 0x98; // begin, end, capacity
    struct Image
    {
        const void* texture;
        float pos[2], size[2], uv[2], uvSize[2];
        uint8_t flag, pad[7];
    };
    static_assert(sizeof(Image) == 0x30);

    struct TextMeasure // TextMeasureData
    {
        float size, linePadding;
        uint8_t flags[8]; // shadow, color symbol
    };
    // Queues the text: the rectangle (x0 x1 y0 y1), string (moved out), color, alpha and measure are copied.
    using DrawTextFn = void(__fastcall*)(void* ctx, void* font, const float* rect, void* text, const float* color, float alpha, int align,
                                         const TextMeasure* measure, const void* caret);
    using ScissorFn = void(__fastcall*)(void* ctx, const float* area); // enableScissorTest: x0 x1 y0 y1
}
