#pragma once

// "Playing Clawz" in the user's Discord profile, sent to the Discord app on this PC through its local pipe. No SDK, no server.
// Switched in the launcher's settings ("discord=0" in %LOCALAPPDATA%\Clawz\launcher.cfg = off), also while playing.
namespace Discord
{
    void Start();
    void Shutdown();
}
