#pragma once
#include <cstdint>
#include <functional>
#include <string>

// Wearing another player's skin: the whole one, with its geometry, cape and animated parts. Three ways carry it: the packet the
// game itself sends when you change your skin (the server passes it on to the others), the same packet given to the client's own
// handler (your own view), and the login of every server joined afterwards. Nothing on disk changes.
namespace SkinWear
{
    bool Install();
    void Wear(uintptr_t skinImpl, const std::string& name); // a skin of the player list or of a player nearby
    void Restore();                                         // the own skin again
    bool Worn();
    uintptr_t WornSkin();  // its impl, 0 = the own
    std::string WornName();
    bool ReadWorn(const std::function<bool(uintptr_t impl)>& read); // it is kept here, also when its player has left; false = none, or read's answer
    void Refresh(); // game's thread: every player's model is built again from the skin they have, only in the own view
    void WearDefault();                                     // clawz.page "skintest": the packet's own default skin, for a try alone in a world
    void DumpLogin(); // clawz.page "skintest:login": what a login would say now, own and worn -> skin-login-own.json / -worn.json
    void TestView(); // "skintest:view": the default skin and back, only in the own view
    void LogOwn(); // clawz.page "skintest:who": whether the own id is known and listed here; changes nothing
    int TakeResult();      // once per Wear / Restore: 1 = done, -1 = it failed, 0 = nothing new
}
