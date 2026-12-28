// Center Crosshair: the vanilla crosshair sits at int(guiSize * 0.5 - size * 0.5) GUI units
// (HudCursorRenderer::render, cvttss2si @ rva 0x8db9eb3), and the GUI size is the window rounded up to a
// multiple of the GUI scale (GuiData = ClientInstance +0x650: window px +0x40/+0x44, GUI units +0x50/+0x54,
// scale +0x5C). Windows not divisible by twice the scale (e.g. 1920x1009 at 4 = 253 units = 1012 px) put
// it off, and the texture's plus is centred on texel 7.5 of 16: measured 2 px left / 2.5 px up at 1009. While the game draws it, the UI world matrix (UI render context +0x10 =
// ScreenContext, +0x18 -> matrix block, world stack deque like the hand pass) is translated by the
// difference, so it's still the game's own (resource pack) texture and invert blend, centred to the pixel.
#include "centercrosshair.h"
#include "common.h"
#include "uitree.h"

namespace
{
    using namespace ModuleUtil;

    class CenterCrosshair : public Module
    {
    public:
        CenterCrosshair() : Module("Center Crosshair", "Puts the vanilla crosshair exactly in the middle of the screen", Category::Hud) {}
    };
    CenterCrosshair* s_center;

    // Top of the screen context's world matrix stack (see hand.cpp), nullptr when unreadable.
    float* WorldTop(uintptr_t screen, uint8_t*& dirty)
    {
        uintptr_t block = 0, map = 0, mapSize = 0, off = 0, size = 0, top = 0;
        if (!screen || !Game::Read(screen + 0x18, block) || !block) return nullptr;
        if (!Game::Read(block + 0x48, map) || !Game::Read(block + 0x50, mapSize) || !Game::Read(block + 0x58, off) || !Game::Read(block + 0x60, size))
            return nullptr;
        if (!map || !size || !mapSize || (mapSize & (mapSize - 1))) return nullptr;
        if (!Game::Read(map + ((off + size - 1) & (mapSize - 1)) * 8, top) || !top) return nullptr;
        dirty = reinterpret_cast<uint8_t*>(block + 0x78);
        return reinterpret_cast<float*>(top);
    }

    // On whole pixels: with an odd window size the exact middle is half a pixel, the pixels' centres then lie right between two texels of
    // the texture and single ones of them take the empty one (a hole in the bar, seen at 1920x1009).
    float OnPixel(float units, float pixels) { return std::ceil(units * pixels - 0.51f) / pixels; }

    // Centre minus where the game puts it, in GUI units.
    bool Offset(uintptr_t control, float& dx, float& dy)
    {
        uintptr_t gui = 0;
        float px[2]{}, units[2]{}, scale = 0.f, size[2]{};
        if (!Game::ClientInstance() || !Game::Read(Game::ClientInstance() + Off::kGuiData, gui) || !gui) return false;
        if (!Game::Read(reinterpret_cast<const void*>(gui + 0x40), px, sizeof px) || !Game::Read(reinterpret_cast<const void*>(gui + 0x50), units, sizeof units) ||
            !Game::Read(gui + 0x5C, scale) || scale < 1.f || scale > 12.f)
            return false;
        if (!control || !Game::Read(reinterpret_cast<const void*>(control + 0x48), size, sizeof size)) return false;
        const float gameX = static_cast<float>(static_cast<int>(units[0] * 0.5f - size[0] * 0.5f));
        const float gameY = static_cast<float>(static_cast<int>(units[1] * 0.5f - size[1] * 0.5f));
        // + half a unit: the vanilla cross_hair texture's plus is centred on texel 7.5 of 16, not 8.
        const float wide = scale * UiTree::HudStretch(); // pixels per unit
        dx = OnPixel(px[0] / wide * 0.5f - size[0] * 0.5f + 0.5f, wide) - gameX;
        dy = OnPixel(px[1] / scale * 0.5f - size[1] * 0.5f + 0.5f, scale) - gameY;
        return std::fabs(dx) < 8.f && std::fabs(dy) < 8.f;
    }
}

void CenterCrosshairCall(const std::function<void()>& draw, uintptr_t uiCtx, uintptr_t control)
{
    float dx = 0.f, dy = 0.f;
    uint8_t* dirty = nullptr;
    uintptr_t screen = 0;
    float* m = s_center && s_center->enabled && Offset(control, dx, dy) && (dx != 0.f || dy != 0.f) && Game::Read(uiCtx + 0x10, screen)
                   ? WorldTop(screen, dirty)
                   : nullptr;
    if (!m) return draw();
    float saved[16];
    memcpy(saved, m, sizeof saved);
    for (int r = 0; r < 4; ++r) m[12 + r] += m[r] * dx + m[4 + r] * dy; // M * translate(dx, dy, 0)
    *dirty = 1;
    draw();
    memcpy(m, saved, sizeof saved);
    *dirty = 1;
}

Module* CreateCenterCrosshair() { return s_center = new CenterCrosshair(); }
