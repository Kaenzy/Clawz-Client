#pragma once
#include <windows.h>
#include <atomic>
#include <string>
#include <vector>

class Module;

#define CLIENT_NAME "Clawz"
#include "version.h" // CLIENT_VERSION
#ifndef CLAWZ_VERSION
#define CLAWZ_VERSION "dev" // client version, from version.txt (build.bat)
#endif

extern std::atomic<bool> g_unload;

void Log(const char* fmt, ...);

namespace Menu
{
    void Init();                                          // fonts + style, after ImGui::CreateContext
    bool HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp); // window thread; true = swallow
    void PollInput(HWND hwnd, float width, float height); // render thread, before ImGui::NewFrame
    void Draw();                                          // between NewFrame and Render
    float BackdropBlur();                                 // 0..1: how much to blur the game behind the menu (dllmain)
    bool IsOpen();
    void OnBind(int vk); // render thread: a key was captured while binding (Esc cancels, Backspace/Delete clears)

    std::vector<Module*> CreateInterfaceModules(); // Watermark and Module List as movable HUD modules

    // Config: menu-owned settings (theme, menu key, ...) as key=value lines.
    void WriteConfig(std::string& out);
    void ReadConfig(const char* key, const char* value);

}
