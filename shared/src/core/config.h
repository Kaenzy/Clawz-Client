#pragma once
#include <string>
#include <vector>

// Persistent settings: %LOCALAPPDATA%\Packages\<Minecraft>\LocalState\clawz.cfg (the game's own
// writable app-data folder). Modules, keybinds, options, HUD positions and menu settings.
namespace Config
{
    void Load(); // after modules are created; enables saved modules
    void Tick(); // render thread: saves ~2 s after anything changed
    void Save(); // on unload
    std::wstring Directory(); // folder of clawz.cfg (with trailing backslash), for other client files

    // Saved configs: every module's state (on/off, keybind, settings, HUD position) under a name, in
    // LocalState\configs\<name>.cfg. Menu preferences (theme, menu key, pinned modules) aren't part of them.
    struct Profile
    {
        std::string name;
        int modulesOn = 0;
        unsigned long long savedAt = 0; // FILETIME
    };
    const std::vector<Profile>& Profiles(); // by name
    bool ValidName(const std::string& name);
    bool SaveProfile(const std::string& name); // the current state, as `name` (overwrites); becomes the active config
    bool LoadProfile(const std::string& name);
    bool DeleteProfile(const std::string& name);
    bool RenameProfile(const std::string& from, const std::string& to);
    const std::string& ActiveProfile(); // last loaded / saved ("" = none)
    bool ActiveModified();               // the active config's file differs from the current state
    // Sharing: the current state as text, and a shared text saved as a new config (its name in `name`).
    std::string Export(const std::string& name);
    bool Import(const std::string& text, std::string& name);
    // Undo the last load.
    bool CanUndo();
    void Undo();
}
