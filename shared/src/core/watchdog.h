#pragma once

// Freeze diagnostics: when no frame is presented for a few seconds while the process still runs,
// logs the call stacks of the game's busy threads (exe addresses as 0x140... VAs, for Ghidra), so a
// game hang (e.g. a chat message the game chokes on) can be found and patched.
namespace Watchdog
{
    void Start();
    void Beat(); // every Present
    void Shutdown();
}
