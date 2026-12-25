// Unlock FPS: dllmain's Present hook applies the settings (sync interval 0 + tearing, optional cap), and the game's
// own options that hold the frame rate down are kept off while the module is on (the user's values come back after):
//   VSync 0x34 (byte, 1 = on): the game reads it once at start and then only in its change listener, which passes it
//     to the renderer, so writing the value does nothing without telling the listeners.
//   Max frame rate 0xF6, and 0xF7 for Vibrant Visuals (int, 0 = unlimited): MinecraftGame::_update sleeps up to it.
#include "common.h"
#include <mutex>
#include "options.h"

extern std::atomic<bool> g_unload; // dllmain.cpp

namespace
{
    using namespace ModuleUtil;

    class UnlockFps : public Module
    {
    public:
        UnlockFps() : Module("Unlock FPS", "Turns off VSync: more FPS and lower input delay", Category::Misc)
        {
            // A steady cap (e.g. 2-3x your monitor's refresh rate) feels smoother than unlimited FPS,
            // whose frame times swing a lot and starve the game's other threads.
            settings.push_back(Setting::MakeToggle("Limit FPS", true));
            settings.push_back(Setting::MakeSlider("Max FPS", 240.f, 30.f, 1000.f, "%.0f").Under(0));
            settings.push_back(Setting::MakeToggle("Low latency", true));
        }
        void OnFrame() override
        {
            State::vsyncOff = true;
            State::fpsLimit = settings[0].on ? settings[1].value : 0.f;
            State::lowLatency = settings[2].on;
            m_hold = true;
        }
        void OnDisable() override
        {
            State::vsyncOff = false;
            State::fpsLimit = 0.f;
            m_hold = false;
            if (g_unload) Options(); // no more game frames for us after this
        }

        // The listeners of these options change the renderer: on the game's thread.
        void Options()
        {
            std::lock_guard lock(m_lock);
            if (!m_hold)
            {
                m_vsync.Restore(), m_maxFps.Restore(), m_maxFpsVibrant.Restore();
                m_logged = false;
                return;
            }
            m_vsync.Apply(), m_maxFps.Apply(), m_maxFpsVibrant.Apply();
            if (m_logged || !m_vsync.Get() || !m_maxFps.Get()) return;
            m_logged = true;
            Log("unlockfps: the game's vsync %d, max fps %d, vibrant visuals %d -> all off", Own(m_vsync), Own(m_maxFps), Own(m_maxFpsVibrant));
        }

    private:
        template <class T>
        static int Own(const GameOptions::Held<T>& o) { return o.saved ? o.previous : o.value; } // the user's setting

        GameOptions::Held<uint8_t> m_vsync{0x34, 0};
        GameOptions::Held<int> m_maxFps{0xF6, 0}, m_maxFpsVibrant{0xF7, 0};
        bool m_logged = false;
        std::atomic<bool> m_hold = false;
        std::mutex m_lock;
    };
    UnlockFps* s_unlock;
}

Module* CreateUnlockFps()
{
    s_unlock = new UnlockFps();
    Game::OnGameThread([] { s_unlock->Options(); });
    return s_unlock;
}
