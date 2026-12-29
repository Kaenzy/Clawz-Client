#pragma once
#include <string>

// What the server writes to the player (chat lines, titles) and typed commands back to it.
namespace ServerText
{
    enum class Kind { Chat, Title, Moved }; // Moved = the server sent the player to another dimension / server
    // Runs on the game's network handler thread. Returning true for a chat line keeps it out of the chat.
    using Listener = bool (*)(Kind, const std::string& text);
    bool Install(Listener listener); // false = the game code wasn't found
    // Sends "/command" the way the chat screen does when it is typed; queued, sent from the client's level tick.
    void Command(const std::string& command);
    // Text Hotkeys: a chat message, or a command when it starts with "/". Same queue.
    bool InstallSay(); // false = the game code wasn't found
    void Say(const std::string& text);
    void Tick(); // the client's level tick
}
