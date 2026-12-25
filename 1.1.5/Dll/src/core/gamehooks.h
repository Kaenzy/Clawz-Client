#pragma once

namespace GameHooks
{
    // Hook the game's CoreWindow input handlers so they are skipped while the menu is open.
    // Call after MH_Initialize; removed with MH_DisableHook(MH_ALL_HOOKS).
    void Install();
    // UI thread, on menu open/close: puts back chat text the menu's typing changed.
    void OnMenuMode(bool open);
}
