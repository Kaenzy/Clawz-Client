#pragma once
// HUD Visibility: where the client's HUD elements are shown (chat, inventory, other screens, main menu), for all of them and
// for single ones, and a key that hides them. Kept as the settings of a module without a card, so configs, the settings
// sync, Reset and the Keybinds window treat them like any others. Its page: ui\visibilitywindow.cpp.
#include "modules.h"
#include <atomic>

namespace HudVisibility
{
    enum Place { kChat, kInventory, kScreens, kMainMenu, kPlaces, kPlaying = kPlaces };
    enum Look { kShow, kFaded, kHide };

    Module* Create(const std::vector<Module*>& all); // after every other module
    float Alpha(const Module& m);                    // how visible m's HUD element is now (0 = not drawn)

    // The page.
    Module& Settings();
    Setting& ForPlace(int place); // Look
    Setting& FadedOpacity();
    Setting& HideKey();
    Setting* Exceptions(const Module& m); // kPlaces settings: 0 = like ForPlace, else Look + 1; null = has none
    inline std::atomic<bool> hidden = false; // the key was pressed
    inline std::atomic<int> pretend = -1;    // clawz.page "hudplace:<place>"
}
