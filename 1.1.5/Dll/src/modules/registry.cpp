// Every module, in menu order: within a tab, modules are listed in the order they are created here.
// Each module lives in modules/<category>/<name>.cpp and exposes one Create function that builds it and
// installs its game hooks (MinHook is initialized before this runs).
#include "modules.h"
#include "camera.h"
#include "menu.h"
#include "movement/movement.h"
#include "fogcontrol.h"
#include "game.h"
#include <windows.h>
#include <cstdlib>
#include <cstring>

Module* CreateNoHurtCam();
Module* CreateFullbright();
Module* CreateZoom();
Module* CreateSmoothCamera();
Module* CreateMotionBlur();
Module* CreateHitColor();
Module* CreateViewmodel();
Module* CreateSwing();
Module* CreateSmoothSneak();
Module* CreateSneakFix();
Module* CreateFreezeFix();
Module* CreateNoAutoOffhand();
Module* CreateChunkFix();
Module* CreateFullscreen();
Module* CreateFovChanger();
Module* CreateStaticFov();
Module* CreateComboCounter();
Module* CreateAspectRatio();
Module* CreatePackChanger();
Module* CreateTimeChanger();
Module* CreateSkybox();
Module* CreateNoRender();
Module* CreateFog();
Module* CreateShaders();
Module* CreateDynamicLights();
Module* CreateBlockOverlay();
Module* CreateBreakProgress();
Module* CreateHitboxes();
Module* CreateEntitySmoothing();
Module* CreateUnlockFps();
Module* CreateChinaHat();
Module* CreateJumpCircles();
Module* CreateWaypoints();
Module* CreateNametags();
Module* CreateItemPhysics();
Module* CreateHotbarAnimations();
Module* CreateFreelook();
Module* CreateFpsCounter();
Module* CreatePing();
Module* CreateServerInfo();
Module* CreateCpsCounter();
Module* CreateCoordinates();
Module* CreateKeystrokes();
Module* CreateArmorHud();
Module* CreateCrosshair();
Module* CreateCenterCrosshair();
Module* CreateItemCounter();
Module* CreateTabList();
Module* CreateWeatherChanger();
Module* CreateFirstPersonBody();
Module* CreateCustomChat();
Module* CreatePerformance();

std::vector<Module*> CreateAllModules()
{
    Camera::Install(); // first: getFov locates the options map that Fullbright / FOV Changer read when built

    // Braced lists are evaluated left to right; within a tab, modules show in this order.
    std::vector<Module*> all = {
        // Render
        CreateFullbright(), CreateShaders(), CreateDynamicLights(), CreateMotionBlur(), CreateFog(), CreateNoRender(), CreateHitColor(),
        CreateAspectRatio(), CreatePackChanger(), CreatePerformance(),
        // Player
        CreateZoom(), CreateFreelook(), CreateFovChanger(), CreateStaticFov(), CreateSmoothCamera(), CreateNoHurtCam(), CreateViewmodel(),
        CreateSwing(), CreateSmoothSneak(), CreateFirstPersonBody(), CreateChinaHat(), CreateJumpCircles(),
        // World (Block Overlay before Break Progress: both find the same block lookup)
        CreateSkybox(), CreateTimeChanger(), CreateWeatherChanger(), CreateNametags(), CreateHitboxes(), CreateBlockOverlay(), CreateBreakProgress(), CreateItemPhysics(),
        CreateWaypoints(),
        // Misc
        CreateFreezeFix(), CreateChunkFix(), CreateSneakFix(), CreateEntitySmoothing(), CreateUnlockFps(), CreateFullscreen(), CreateNoAutoOffhand(),
    };
    // HUD
    for (Module* m : Menu::CreateInterfaceModules()) all.push_back(m); // Watermark, Module List (ui)
    for (Module* m : {CreateFpsCounter(), CreatePing(), CreateServerInfo(), CreateCpsCounter(), CreateComboCounter(), CreateCoordinates(), CreateKeystrokes(),
                      CreateArmorHud(), CreateItemCounter(), CreateTabList(), CreateCrosshair(), CreateCenterCrosshair(), CreateCustomChat(), CreateHotbarAnimations()})
        all.push_back(m);
    for (Module* m : CreateMovementModules()) all.push_back(m); // Toggle Sneak, Toggle Sprint, Auto Sprint (Movement), Anti-AFK (Misc)
    // Card icons (Segoe Fluent Icons / MDL2 codepoints, in both fonts).
    static const std::pair<const char*, unsigned> kIcons[] = {
        // HUD
        {"Watermark", 0xE734}, {"Module List", 0xE8FD}, {"FPS Counter", 0xE9D2}, {"Ping", 0xE701}, {"Server Info", 0xE968},
        {"CPS Counter", 0xE962}, {"Combo Counter", 0xECAD}, {"Coordinates", 0xECAF}, {"Keystrokes", 0xE765}, {"Armor HUD", 0xEA18}, {"Item Counter", 0xE7BF}, {"Tab List", 0xE716},
        {"Custom Crosshair", 0xE710}, {"Center Crosshair", 0xECE9}, {"Custom Chat", 0xE8BD}, {"Hotbar Animations", 0xE8A9},
        // Render
        {"Fullbright", 0xE706}, {"Shaders", 0xE794}, {"Dynamic Lights", 0xE82F}, {"Motion Blur", 0xEDA8}, {"Fog", 0xE753},
        {"No Render", 0xED1A}, {"Hit Color", 0xE790}, {"Aspect Ratio", 0xE7A8}, {"Resource Packs", 0xE81E}, {"Performance", 0xEC4A},
        // Movement
        {"Toggle Sneak", 0xE74B}, {"Toggle Sprint", 0xE726}, {"Auto Sprint", 0xE945},
        // Player
        {"Zoom", 0xE8A3}, {"Freelook", 0xE7AD}, {"FOV Changer", 0xE740}, {"Static FOV", 0xE72E}, {"Smooth Camera", 0xE722},
        {"No Hurt Cam", 0xEA92}, {"Viewmodel", 0xE7C2}, {"Swing", 0xEE35}, {"Smooth Sneak", 0xECE7}, {"First Person Body", 0xE7EE}, {"China Hat", 0xE879},
        {"Jump Circles", 0xEA3A},
        // World
        {"Skybox", 0xE708}, {"Time Changer", 0xE823}, {"Weather Changer", 0xE9E9}, {"Nametags", 0xE8EC}, {"Hitboxes", 0xE9A6}, {"Block Overlay", 0xE8B2},
        {"Break Progress", 0xEC7A}, {"Item Physics", 0xE7B8}, {"Waypoints", 0xE707},
        // Misc
        {"Anti-AFK", 0xEC32}, {"Sneak Fix", 0xE90F}, {"Freeze Fix", 0xE9F5}, {"Chunk Fix", 0xE80A}, {"Entity Smoothing", 0xE895}, {"Unlock FPS", 0xEC4A}, {"Fullscreen", 0xE740}, {"No Auto Offhand", 0xE8DE},
    };
    for (Module* m : all)
        for (const auto& [name, icon] : kIcons)
            if (!strcmp(m->name, name)) m->icon = icon;
    return all;
}

namespace Modules
{
    uint8_t* FindPattern(const char* sig)
    {
        std::vector<int> pat;
        for (const char* p = sig; *p;)
        {
            if (*p == ' ') { ++p; continue; }
            if (*p == '?') { pat.push_back(-1); while (*p == '?') ++p; continue; }
            pat.push_back(static_cast<int>(strtoul(p, const_cast<char**>(&p), 16)));
        }

        auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
        auto sec = IMAGE_FIRST_SECTION(nt);
        for (int s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++sec)
        {
            if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            uint8_t* start = base + sec->VirtualAddress;
            size_t size = sec->Misc.VirtualSize;
            for (size_t i = 0; i + pat.size() <= size; ++i)
            {
                size_t j = 0;
                while (j < pat.size() && (pat[j] == -1 || start[i + j] == pat[j])) ++j;
                if (j == pat.size()) return start + i;
            }
        }
        return nullptr;
    }

    void EngineFrame() { FogControl::Apply(); } // after every module said what it wants from the fog
    void EngineShutdown() { FogControl::Release(); }
    float HudAlpha(const Module& m) { return Game::LocalPlayer() || !strcmp(m.name, "Watermark") ? 1.f : 0.f; } // main menu: the watermark only
}
