// No Hurt Cam: byte patch in the camera hurt-tilt function (Java: GameRenderer.bobHurt), 1.1.5.0 @ 0x1405B69C0.
//   cmp dword ptr [rbx+0xE6C], 0   ; Mob::hurtTime
//   jle skip                       ; 0F 8E rel32  ->  90 E9 rel32 (always skip)
#include "modules.h"

Module* CreateNoHurtCam()
{
    return new PatchModule("No Hurt Cam", "Removes the camera shake when you take damage", Category::Player,
                           "83 BB 6C 0E 00 00 00 0F 8E ?? ?? ?? ?? 66 0F 6E 83 70 0E 00 00", 7, {0x0F, 0x8E}, {0x90, 0xE9});
}
