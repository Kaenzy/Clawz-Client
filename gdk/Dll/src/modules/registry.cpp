// Every module of the GDK clients, in menu order (within a tab, modules are listed in creation order).
// What is in, what is left out and why: ../../FEATURES.md.
#include "hudvisibility.h"
#include "modules.h"
#include "menu.h"
#include "camera.h"
#include "world.h"
#include "movement.h"
#include "game.h"
#include "uitree.h"
#include <cstring>
#include <utility>

Module* CreateMotionBlur();
Module* CreateSaturation();
Module* CreateFpsCounter();
Module* CreateCpsCounter();
Module* CreateCoordinates();
Module* CreateKeystrokes();
Module* CreateResourcePacks();
Module* CreateFullbright();
Module* CreateHitColor();
Module* CreateAspectRatio();
Module* CreateFog();
Module* CreateEntitySmoothing();
Module* CreateNoRender();
Module* CreateItemPhysics();
Module* CreatePing();
Module* CreateServerInfo();
Module* CreateHotbarAnimations();
Module* CreateGameChat();
Module* CreateCenterCrosshair();
Module* CreateCrosshair();
Module* CreateItemCounter();
Module* CreateArmorHud();
Module* CreateTabList();
Module* CreateFreelook();
Module* CreateSnaplook();
Module* CreateUnlockFps();
Module* CreatePauseFpsLimit();
Module* CreateComboCounter();
Module* CreateZoom();
Module* CreateFovChanger();
Module* CreateSmoothCamera();
Module* CreateTimeChanger();
Module* CreateWeatherChanger();
Module* CreateHitboxes();
Module* CreateThirdPersonNametag();
Module* CreateWaypoints();
Module* CreateBlockOverlay();
Module* CreateBreakProgress();
Module* CreateChinaHat();
Module* CreateJumpCircles();
Module* CreateStaticFov();
Module* CreateFastInventory();
Module* CreateCloseRecipeBook();
Module* CreateCenterMouse();
Module* CreateNoHurtCam();
Module* CreateViewmodel();
Module* CreateNoAutoOffhand();
Module* CreateSwing();
Module* CreateTextHotkeys();
Module* CreateSkinStealer();
Module* CreateHiveUtils();
Module* CreateHiveStats();

std::vector<Module*> CreateAllModules()
{
    World::Install();
    Camera::Install(); // first: Zoom / FOV Changer / Smooth Camera check its hooks when built
    std::vector<Module*> all = {
        // Render
        CreateFullbright(),
#if CLAWZ_PACK_SWITCH
        CreateResourcePacks(),
#endif
        CreateMotionBlur(),
        CreateSaturation(),
        CreateHitColor(),
        CreateAspectRatio(),
        CreateFog(),
        CreateNoRender(),
        CreateThirdPersonNametag(),
    };
    for (Module* m : CreateMovementModules()) all.push_back(m);
    for (Module* m : {
        // Player
        CreateZoom(),
        CreateFreelook(),
        CreateSnaplook(),
        CreateFovChanger(),
        CreateSmoothCamera(),
        CreateChinaHat(),
        CreateJumpCircles(),
        CreateStaticFov(),
        CreateNoHurtCam(),
        CreateViewmodel(),
        CreateSwing(),
        CreateFastInventory(),
        CreateCloseRecipeBook(),
        CreateCenterMouse(),
        // World
        CreateTimeChanger(),
        CreateWeatherChanger(),
        CreateHitboxes(),
        CreateWaypoints(),
        CreateBlockOverlay(),
        CreateBreakProgress(),
        CreateItemPhysics(),
        // Misc
        CreateEntitySmoothing(),
        CreateUnlockFps(),
        CreatePauseFpsLimit(),
        CreateNoAutoOffhand(),
        CreateTextHotkeys(),
        CreateSkinStealer(),
        CreateHiveUtils(),
         })
        all.push_back(m);
    // HUD
    for (Module* m : Menu::CreateInterfaceModules()) all.push_back(m); // Watermark, Module List (ui)
    for (Module* m : {CreateFpsCounter(), CreatePing(), CreateServerInfo(), CreateCpsCounter(), CreateComboCounter(), CreateHiveStats(), CreateCoordinates(), CreateKeystrokes(), CreateArmorHud(), CreateItemCounter(), CreateTabList(), CreateCrosshair(), CreateCenterCrosshair(), CreateHotbarAnimations(), CreateGameChat()})
        all.push_back(m);
    // Card icons (Segoe Fluent Icons / MDL2 codepoints, in both fonts).
    static const std::pair<const char*, unsigned> kIcons[] = {
        // HUD
        {"Watermark", 0xE734}, {"Module List", 0xE8FD}, {"FPS Counter", 0xE9D2}, {"Ping", 0xE701}, {"Server Info", 0xE968},
        {"CPS Counter", 0xE962}, {"Combo Counter", 0xECAD}, {"Hive Stats", 0xE9F9}, {"Coordinates", 0xECAF}, {"Keystrokes", 0xE765}, {"Armor HUD", 0xEA18}, {"Item Counter", 0xE7BF}, {"Tab List", 0xE716},
        {"Custom Crosshair", 0xE710}, {"Center Crosshair", 0xECE9}, {"Hotbar Animations", 0xE8A9}, {"Game Chat", 0xE8BD},
        // Render
        {"Fullbright", 0xE706}, {"Resource Packs", 0xE81E}, {"Motion Blur", 0xEDA8}, {"Saturation", 0xEB42}, {"Fog", 0xE753},
        {"No Render", 0xED1A}, {"Hit Color", 0xE790}, {"Aspect Ratio", 0xE7A8}, {"Third Person Nametag", 0xE8EC},
        // Movement
        {"Toggle Sneak", 0xE74B}, {"Toggle Sprint", 0xE726}, {"Auto Sprint", 0xE945},
        // Player
        {"Zoom", 0xE8A3}, {"Freelook", 0xE7AD}, {"Snaplook", 0xE7A7}, {"FOV Changer", 0xE740}, {"Static FOV", 0xE72E}, {"No Hurt Cam", 0xEB51}, {"Smooth Camera", 0xE722},
        {"Viewmodel", 0xE7C2}, {"Swing", 0xEE35}, {"China Hat", 0xE879},
        {"Jump Circles", 0xEA3A}, {"Fast Inventory", 0xE8A7}, {"Close Recipe Book", 0xE82D}, {"Center Mouse", 0xE8B0},
        // World
        {"Time Changer", 0xE823}, {"Weather Changer", 0xE9E9}, {"Hitboxes", 0xE9A6}, {"Block Overlay", 0xE8B2},
        {"Break Progress", 0xEC7A}, {"Item Physics", 0xE7B8}, {"Waypoints", 0xE707},
        // Misc
        {"Anti-AFK", 0xEC32}, {"Entity Smoothing", 0xE895}, {"Unlock FPS", 0xEC4A}, {"Pause FPS Limit", 0xE769}, {"No Auto Offhand", 0xE8DE}, {"Text Hotkeys", 0xE8BD}, {"Skin Stealer", 0xE77B}, {"Hive Utils", 0xE72C},
    };
    for (Module* m : all)
        for (const auto& [name, icon] : kIcons)
            if (!strcmp(m->name, name)) m->icon = icon;
    all.push_back(HudVisibility::Create(all));
    return all;
}

namespace Modules
{
    uint8_t* FindPattern(const char* sig) { return Game::Find(sig); }
    void EngineFrame() {}
    void EngineShutdown() {}
    float HudAlpha(const Module& m) { return HudVisibility::Alpha(m); }
}
