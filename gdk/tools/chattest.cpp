// Game Chat's mapping (modules/hud/chatlayout.h) without the game: tools\chattest.bat
#include "chatlayout.h"
#include <cmath>
#include <cstdio>

static int s_bad = 0;
static void Check(bool ok, const char* what) { printf("%s %s\n", ok ? "ok " : "BAD", what), s_bad += !ok; }
static bool Near(float a, float b) { return std::fabs(a - b) < 0.01f; }

int main()
{
    // 1920 px at 4 px per unit: chat 192 units wide, three lines of 10, the first one pushed out above the panel.
    ChatLayout l;
    l.x = 0, l.y = 32, l.w = 192, l.bottom = 62; // lines at 22, 32 and 42 (two rows)
    float x0 = 0, y0 = 32, x1 = 190, y1 = 42;
    Check(!l.Map(x0, y0, x1, y1) && x0 == 0 && y0 == 32, "not placed: nothing moves");

    l.Place(100, 60, 1.5f, false);
    Check(l.Map(x0, y0, x1, y1) && Near(x0, 100) && Near(y0, 60) && Near(x1, 100 + 285) && Near(y1, 75), "line's background: top of the box, 1.5x");
    x0 = 2, y0 = 42, x1 = 187, y1 = 62;
    Check(l.Map(x0, y0, x1, y1) && Near(x0, 103) && Near(y0, 75) && Near(y1, 105), "text of a two-line message keeps its indent");
    x0 = 0, y0 = 22, x1 = 190, y1 = 32;
    Check(l.Map(x0, y0, x1, y1) && x1 < 0, "line pushed out of the panel stays out of sight");

    l.Place(10, 180, 2.f, true);
    x0 = 0, y0 = 42, x1 = 190, y1 = 62;
    Check(l.Map(x0, y0, x1, y1) && Near(y1, 180 + ChatLayout::kBoxHeight * 2) && Near(y0, y1 - 40), "lower half: the newest line is at the bottom of the box");

    printf("%s\n", s_bad ? "FAILED" : "ALL OK");
    return s_bad;
}
