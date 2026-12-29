#pragma once
// The player's own values of the game options that modules hold (GameOptions::Held), in %LOCALAPPDATA%\Clawz\clawz-options.txt:
// one file for all versions, as a game update keeps the game's settings.
// The game saves the value an option has at that moment, so a held one ends up in its options.txt: after a restart it looked
// like the player's own, and switching the module off changed nothing (Unlock FPS: VSync stayed off for good).
// Any thread. No game code in here: gdk\tools\optionstest.bat.
#include <vector>

namespace PlayerOptions
{
    void Keep(int id, int value);      // before the option is held: what the player has set
    bool Get(int id, int& value);      // false = not held, or the player's value is the held one
    void GivenBack(int id);            // the option has the player's value again; forgotten once the game is told to save it
    std::vector<int> TakeGivenBack();  // the game's thread: these are to be saved
    bool FirstRun();                   // there was no file yet: clients before it have held options without keeping anything
    int ForgottenVsync();              // the player's VSync before such a client turned it off, by the logs of all versions. 0 = it never did
}
