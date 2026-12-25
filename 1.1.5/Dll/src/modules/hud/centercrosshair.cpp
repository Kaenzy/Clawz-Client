// Center Crosshair: the game's own crosshair (any resource pack's) drawn exactly in the middle.
// HudCursorRenderer::render @0x140187C50 places it at int(screenPx * invGuiScale) * 0.5 - size * 0.5 per
// axis; the int cut moves it up to half a GUI pixel (= 1-2 screen px) up / left of the centre (e.g.
// 1000 px tall at scale 3: 333.33 -> 333). The patch drops both cuts (cvttss2si + movd + cvtdq2ps ->
// movaps + 8-byte nop), so the texture is centred on the real screen centre. Bytes = 0x140187F58..+0x4C.
#include "modules.h"

namespace
{
    std::vector<uint8_t> Bytes(const char* hex)
    {
        std::vector<uint8_t> out;
        for (const char* p = hex; *p;)
        {
            if (*p == ' ') { ++p; continue; }
            out.push_back(static_cast<uint8_t>(strtoul(p, const_cast<char**>(&p), 16)));
        }
        return out;
    }
}

Module* CreateCenterCrosshair()
{
    // x: cvttss2si eax,xmm0; movd xmm7,eax; cvtdq2ps xmm7,xmm7 ... y: same into xmm6 (rest unchanged).
    const char* original = "F3 0F 2C C0 66 0F 6E F8 0F 5B FF F3 0F 10 15 05 D3 06 01 F3 0F 59 FA 41 0F 28 C0 F3 0F 59 C2 F3 0F 5C F8 "
                           "48 8B 82 70 01 00 00 48 8B 48 38 66 0F 6E 81 BC 00 00 00 0F 5B C0 F3 0F 59 05 23 B2 78 01 "
                           "F3 0F 2C C0 66 0F 6E F0 0F 5B F6";
    const char* patched = "0F 28 F8 0F 1F 84 00 00 00 00 00 F3 0F 10 15 05 D3 06 01 F3 0F 59 FA 41 0F 28 C0 F3 0F 59 C2 F3 0F 5C F8 "
                          "48 8B 82 70 01 00 00 48 8B 48 38 66 0F 6E 81 BC 00 00 00 0F 5B C0 F3 0F 59 05 23 B2 78 01 "
                          "0F 28 F0 0F 1F 84 00 00 00 00 00";
    return new PatchModule("Center Crosshair", "Puts the game's own crosshair exactly in the middle (resource pack crosshairs too)",
                           Category::Hud, "66 0F 6E 81 B8 00 00 00 0F 5B C0 F3 0F 59 05 ?? ?? ?? ?? F3 0F 2C C0 66 0F 6E F8", 0x13,
                           Bytes(original), Bytes(patched));
}
