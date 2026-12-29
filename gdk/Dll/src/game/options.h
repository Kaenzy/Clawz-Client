#pragma once
// Game options (1.26). Every Options getter does: option = options->vtable[1](options, &out, id), then
// follows the override chain (option +8 -> +0x238, while non-null) and reads the value: float / int at
// +0x18, bool at +0x10 (its default at +0x11). Option ids by save name: tools\optid.py (or the
// registration function 0x20baef0: `mov edx, <id>` before the Option base constructor call 0x91b690). The Options object is captured from the Options::getGamma hook (Fullbright).
#include <cstdint>
#include <type_traits>
#include "playeroptions.h"

namespace GameOptions
{
    constexpr int kGamma = 0x32, kPerspective = 3, kHideHand = 0x1A6;
    constexpr int kFov = 0x2F; // float degrees (3 before gamma, as in 1.1.5: 0x21 / 0x24)
    constexpr int kDamageBobbing = 0x27; // gfx_damagebobbing, float 0..1 (hurt camera tilt)
    constexpr int kFovToggle = 0x1B2;    // gfx_field_of_view_toggle, bool: "FOV can be altered by gameplay"

    constexpr int kFullKeyboard = 0x187; // ctrl_fullkeyboardgameplay, bool: the second keyboard layout is used

    void Capture(void* options); // from any Options getter hook
    void* Object();
    // Address of an option's value (+0x18 of the effective option), nullptr when unknown.
    void* Value(int id);
    bool Notify(int id); // tells the option's listeners its value changed (after writing it directly)
    template <class T>
    T* As(int id) { return static_cast<T*>(Value(id)); }
    inline bool* Bool(int id) { return Value(id) ? static_cast<bool*>(Value(id)) - 8 : nullptr; }

    void SaveGivenBack(); // the game's thread, every frame: has the game save what Restore gave back

    // Holds an option at a value while a module wants it (Apply every frame), then puts the player's own value back
    // (Restore, from OnDisable or every frame while off). The player's value outlives a restart: PlayerOptions.
    template <class T>
    struct Held
    {
        int id;
        T value;
        T* Get() const
        {
            if constexpr (std::is_same_v<T, bool>) return Bool(id);
            else return As<T>(id);
        }
        T Own() const // the player's setting
        {
            int own = 0;
            return PlayerOptions::Get(id, own) ? static_cast<T>(own) : value;
        }
        void Apply()
        {
            T* v = Get();
            if (!v || *v == value) return;
            PlayerOptions::Keep(id, static_cast<int>(*v)); // first: the game may save at any time
            *v = value;
            Notify(id);
        }
        void Restore()
        {
            int own = 0;
            if (!PlayerOptions::Get(id, own)) return;
            T* v = Get();
            if (!v) return;
            if (*v == value) *v = static_cast<T>(own), Notify(id); // else the player has changed it since
            PlayerOptions::GivenBack(id);
        }
    };
}
