#pragma once
// The player's own movement keys as Minecraft uses them right now, read from the layout in its memory (never changed).
// Not from options.txt: "restore" in the settings isn't written there at once.
namespace GameKeys
{
    enum Action { kForward, kLeft, kBack, kRight, kJump, kSneak, kSprint, kCount };
    struct Keys
    {
        int vk[4] = {}; // virtual-key codes (mouse buttons too), 0 = none
        bool operator==(const Keys&) const = default;
    };
    // Follows changes at once; cheap enough for every frame.
    const Keys& Get(Action action);
#ifdef CLAWZ_DEV
    void DebugLayout(const char* text); // clawz.page "gamekeys:<full 0/1>;<action>=<code>[,<code>];...": a layout of our own (test host)
#endif
}
