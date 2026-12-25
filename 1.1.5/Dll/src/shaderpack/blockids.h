#pragma once
#include <map>
#include <string>
#include <vector>

// Block ids for shader packs (Iris mc_Entity) from the game's block graphics (blockids.cpp): the atlas rectangles
// of every block face, tagged with the id block.properties gives that block's name.
namespace BlockIds
{
    struct Rect
    {
        float u0, v0, u1, v1; // atlas UV
        int id;
    };
    // `ids` = Config::blockIds. Empty until the game has loaded its block graphics.
    std::vector<Rect> AtlasRects(const std::map<std::string, int>& ids, int* blocksNamed = nullptr);
    void Dump(int id); // dev: clawz.page "bgdump:<block id>"
}
