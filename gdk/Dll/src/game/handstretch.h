#pragma once
// Making the first-person hand wider on the screen (Aspect Ratio); checked by tools/enginetest.cpp.
// InGamePlayScreen::_renderTransparentFirstPerson3DObjects pushes the inverse of the camera's view onto the world stack and the
// hand is drawn on top of that, so its world matrix is V^-1 * hand: scaling its x row would stretch along the world's x axis,
// not the screen's. Needed is V^-1 * S * V * world. A plain S = scale x by k also pushes the hand away from the middle of the
// screen (k times as far); the hand has to stay where it is, so S keeps the vertical line through the grip in place:
// x' = x + (k - 1) * (x + slope * z), slope = x / -z of the grip as the camera sees it (z is negative in front of it).
// Matrices are column-major; the view is a rotation and a translation.
namespace HandStretch
{
    // The held item's usual spot in the hand's space; the off hand is its mirror image.
    constexpr float kGrip[3] = {0.56f, -0.52f, -0.72f}, kOffGrip[3] = {-0.56f, -0.52f, -0.72f};

    // Everything drawn with this world matrix: x' = x + a * x + b * z, as the camera sees it.
    inline void Shear(float* world, const float* view, float a, float b)
    {
        const float right[3] = {view[0], view[4], view[8]}; // the view's x row: the screen's x axis in the world
        const float length = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
        if (length <= 0.f) return;
        float row[4];
        for (int i = 0; i < 4; ++i) row[i] = (a * view[i * 4] + b * view[i * 4 + 2]) / length;
        for (int column = 0; column < 4; ++column)
        {
            float* c = world + column * 4;
            const float x = row[0] * c[0] + row[1] * c[1] + row[2] * c[2] + row[3] * c[3];
            for (int i = 0; i < 3; ++i) c[i] += right[i] * x;
        }
    }
    // Where a grip is on the screen: x / depth, 0 = the middle (also when it is not in front of the camera).
    inline float Slope(const float* world, const float* view, const float* grip)
    {
        float w[3];
        for (int i = 0; i < 3; ++i) w[i] = world[i] * grip[0] + world[4 + i] * grip[1] + world[8 + i] * grip[2] + world[12 + i];
        const float x = view[0] * w[0] + view[4] * w[1] + view[8] * w[2] + view[12];
        const float z = view[2] * w[0] + view[6] * w[1] + view[10] * w[2] + view[14];
        return z < -0.05f ? x / -z : 0.f;
    }
    inline void Widen(float* world, const float* view, float k, float slope) { Shear(world, view, k - 1.f, (k - 1.f) * slope); }
    // by * from = to: moves everything that is drawn on top of `from` over to `to`, whatever the game has multiplied to it since.
    inline bool Between(const float* from, const float* to, float* by)
    {
        const float *a = from, *b = from + 4, *c = from + 8;
        const float bc[3] = {b[1] * c[2] - b[2] * c[1], b[2] * c[0] - b[0] * c[2], b[0] * c[1] - b[1] * c[0]};
        const float det = a[0] * bc[0] + a[1] * bc[1] + a[2] * bc[2];
        if (!(det > 1e-9f || det < -1e-9f)) return false;
        const float inverse[3][3] = {{bc[0] / det, bc[1] / det, bc[2] / det}, // rows
                                     {(c[1] * a[2] - c[2] * a[1]) / det, (c[2] * a[0] - c[0] * a[2]) / det, (c[0] * a[1] - c[1] * a[0]) / det},
                                     {(a[1] * b[2] - a[2] * b[1]) / det, (a[2] * b[0] - a[0] * b[2]) / det, (a[0] * b[1] - a[1] * b[0]) / det}};
        for (int column = 0; column < 3; ++column)
        {
            for (int i = 0; i < 3; ++i) by[column * 4 + i] = to[i] * inverse[0][column] + to[4 + i] * inverse[1][column] + to[8 + i] * inverse[2][column];
            by[column * 4 + 3] = 0.f;
        }
        for (int i = 0; i < 3; ++i) by[12 + i] = to[12 + i] - by[i] * from[12] - by[4 + i] * from[13] - by[8 + i] * from[14];
        by[15] = 1.f;
        return true;
    }
}
