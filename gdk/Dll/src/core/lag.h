#pragma once

// Development builds: plays with more ping, to try what depends on it. The file clawz.lag in the data folder holds the
// milliseconds (read when the client is loaded; no file = off). Every UDP packet the game sends waits that long.
namespace Lag
{
    void Start();
    void Shutdown();
}
