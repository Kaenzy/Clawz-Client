#pragma once
#include "world.h"
#include <vector>

// Where the game's own name tags are in the frame being drawn (nametags.cpp). Read only: the tags are the game's.
namespace NameTags
{
    struct Tag
    {
        World::Vec3 at;    // world position, as the game gives it
        World::Vec3 camera; // the frame it was drawn in was seen from here
        float scale;       // times the game's own size
        float halfWidth;   // of the widest line, font pixels
        float lineHeight;  // font pixels
        int lines;
        bool own;          // the local player's
    };
    void Install();
    void Want(bool on); // collect them (Motion Blur)
    std::vector<Tag> Last(); // as drawn in the last world frame
    // The tag's corners on the screen, 0..1, clockwise from the top left (x, y each). false = not in view. View and projection as World::Camera gives them.
    bool Corners(const Tag& tag, const float view[16], const float proj[16], float corners[8]);
}
