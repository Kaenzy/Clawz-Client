#pragma once
// Where the game's HUD chat goes when it is moved / resized (Game Chat): plain math in UI units, no game code, tested by
// tools/chattest.bat. The game lays its chat out as always; every image and text the chat's controls draw is mapped to the
// new place.
#include <algorithm>

struct ChatLayout
{
    static constexpr float kBoxHeight = 50.f; // the HUD editor's box: five lines of the game's font

    // What the game laid out: the chat panel, and where its last line ends.
    float x = 0.f, y = 0.f, w = 0.f, bottom = 0.f;

    // The mapping: p -> to + (p - from) * scale.
    bool active = false;
    float scale = 1.f, fromX = 0.f, fromY = 0.f, toX = 0.f, toY = 0.f;

    // boxX / boxY: top left of the user's box. In the lower half of the screen the newest line sits at the bottom of the
    // box and the chat grows upwards, so it can't run out of the picture; otherwise it starts at the top like the game's.
    void Place(float boxX, float boxY, float s, bool growUp)
    {
        active = true, scale = s;
        fromX = x, toX = boxX;
        fromY = growUp ? std::max(bottom, y) : y;
        toY = growUp ? boxY + kBoxHeight * s : boxY;
    }
    // Maps a rectangle one of the chat's controls draws; false = unchanged.
    bool Map(float& x0, float& y0, float& x1, float& y1) const
    {
        if (!active) return false;
        // Lines pushed out above the panel are off the screen in the game's own place: keep them out of sight.
        const float hide = (y0 + y1) * 0.5f < y ? -20000.f : 0.f;
        x0 = toX + (x0 - fromX) * scale + hide, x1 = toX + (x1 - fromX) * scale + hide;
        y0 = toY + (y0 - fromY) * scale, y1 = toY + (y1 - fromY) * scale;
        return true;
    }
};
