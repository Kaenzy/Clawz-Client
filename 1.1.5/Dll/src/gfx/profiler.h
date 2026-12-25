#pragma once
#include <d3d11.h>

// Render profiler (debug, clawz.page): frame times, CPU/GPU time per frame phase, D3D11 call counts
// (draws, buffer binds, uploads, buffer creation) and per-thread CPU use over a recording. Summary goes to
// clawz.log, per-frame rows to AC\Temp\clawz-perf-<label>.csv. Its context/device hooks are only enabled
// while recording, so it costs nothing otherwise.
//   perf:<seconds>[:label]   record (standing still / whatever the player does)
//   perf:turn:<seconds>      record while the camera turns 360 degrees over the recording
//   perf:fly:<seconds>       record while holding forward + sprint
//   perf:rebuild:<seconds>   drop every chunk mesh at the start (as when joining) and time the rebuild
// Dev builds only (build.bat dev): release builds get the empty stubs below.
#ifdef CLAWZ_DEV
namespace Profiler
{
    void Install(ID3D11Device* device, ID3D11DeviceContext* context); // Present thread, once the renderer exists
    void Release();
    void Command(const char* args); // the text after "perf:"
    bool Recording();

    // Frame phase marks, Present thread (other threads are ignored).
    void MarkFrameStart();   // the game's Present returned: next frame begins
    void MarkWorldEnd();     // UI compositor stage entered: the world (terrain, entities, hand) is done
    void MarkStageWorkEnd(); // our post / blur at the UI stage done, the game's HUD is drawn next
    void MarkOverlayStart(); // our Present hook starts (game HUD / screens done)
    void MarkPresent();      // just before the game's Present (our overlay and the FPS limiter done)
}
#else
namespace Profiler
{
    inline void Install(ID3D11Device*, ID3D11DeviceContext*) {}
    inline void Release() {}
    inline void Command(const char*) {}
    inline bool Recording() { return false; }
    inline void MarkFrameStart() {}
    inline void MarkWorldEnd() {}
    inline void MarkStageWorkEnd() {}
    inline void MarkOverlayStart() {}
    inline void MarkPresent() {}
}
#endif
