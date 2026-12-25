#pragma once
// A player's chunk view (ChunkViewSource): the circle of chunk columns kept around its owner. Player +0x13B8 is the
// player's own view (the local player's = everything the client holds), ServerPlayer +0x1640 the view the integrated
// server sends from. Recentred by 0x140B8BAA0 once the owner is 16 blocks away from the last centre.
#include "game.h"
#include <cmath>
#include <cstdint>

struct ChunkView
{
    enum : uintptr_t
    {
        kLo = 0xF8, kHi = 0x104, kRow = 0x110, kPlane = 0x11C, // chunk coordinates of the square around the circle, strides
        kCells = 0x128,   // LevelChunk* [begin, end), empty until the first move
        kCircle = 0x158,  // 1 = circle test, 0 = the whole square
        kOwner = 0x160,   // Player*
        kRadius = 0x168,  // blocks (= the player's chunk radius +0x1574 x 16)
        kLocked = 0x16C,  // 1 = doesn't move
        kLast = 0x170,    // position of the last move (y always 0)
    };
    static constexpr uint8_t kLoaded = 8; // LevelChunk +0x68: 0 = created empty, 8 = has its blocks

    float last[3] = {};
    int radius = 0, lo[3] = {}, hi[3] = {}, row = 0, plane = 0;
    uintptr_t begin = 0, end = 0;

    bool Read(uintptr_t view)
    {
        return view && Game::Read(view + kLast, last) && Game::Read(view + kRadius, radius) && Game::Read(view + kLo, lo) &&
               Game::Read(view + kHi, hi) && Game::Read(view + kRow, row) && Game::Read(view + kPlane, plane) &&
               Game::Read(view + kCells, begin) && Game::Read(view + kCells + 8, end);
    }
    uintptr_t At(int x, int z) const // the column's LevelChunk, 0 = not in this view
    {
        if (x < lo[0] || x > hi[0] || z < lo[2] || z > hi[2]) return 0;
        const uintptr_t at = begin + 8 * (intptr_t(x - lo[0]) + intptr_t(z - lo[2]) * row - intptr_t(lo[1]) * plane);
        uintptr_t chunk = 0;
        return at >= begin && at < end && Game::Read(at, chunk) ? chunk : 0;
    }
    static int State(uintptr_t chunk)
    {
        uint8_t s = 0;
        return chunk && Game::Read(chunk + 0x68, s) ? s : -1;
    }
    int Cx() const { return int(std::floor(last[0] / 16)); }
    int Cz() const { return int(std::floor(last[2] / 16)); }
    template <class F> void Each(F&& f) const // f(x, z, chunk)
    {
        for (int z = lo[2]; z <= hi[2]; ++z)
            for (int x = lo[0]; x <= hi[0]; ++x)
                if (const uintptr_t c = At(x, z)) f(x, z, c);
    }
};
