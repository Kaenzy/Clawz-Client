// Freelook: the camera turn hook (camera.cpp) turns a rotation offset instead of the player; the
// camera setup hook (@0x1405BA320) builds the view with that offset just for that call.
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Freelook
    class Freelook : public Module
    {
    public:
        Freelook() : Module("Freelook", "Hold the key to look around without turning", Category::Player)
        {
            key = 'V';
            holdKey = true;
            keyHint = "Hold this key to look around";
            settings.push_back(Setting::MakeToggle("Third person", true));
            settings.push_back(Setting::MakeToggle("Toggle instead of hold", false));
        }

        void OnFrame() override
        {
            const bool down = key && State::keyDown[key] && InWorldInput();
            bool active = down;
            if (settings[1].on)
            {
                if (down && !m_wasDown) m_toggled = !m_toggled;
                if (!InWorldInput() && State::gameCursorVisible) m_toggled = false; // a screen opened
                active = m_toggled;
            }
            m_wasDown = down;
            Apply(active);
        }
        void OnDisable() override
        {
            m_toggled = false;
            Apply(false);
        }

    private:
        bool m_wasDown = false, m_toggled = false, m_active = false;
        int m_savedPerspective = 0;

        void Apply(bool active)
        {
            if (active == m_active) return;
            m_active = active;
            if (active)
            {
                State::freelookYaw = 0.f;
                State::freelookPitch = 0.f;
                m_savedPerspective = Perspective();
                if (settings[0].on && m_savedPerspective == 0) SetPerspective(1);
            }
            else if (settings[0].on && m_savedPerspective == 0)
                SetPerspective(0);
            State::freelook = active;
        }
    };

    // Camera setup (GameRenderer, matrix stack, partial tick) @0x1405BA320: builds the view matrix from
    // the camera entity's rotation (current + previous tick, +0xB8..+0xC4). Freelook gives it the
    // offset rotation for just this call, so the player model and movement keep the real one.
    using SetupCameraFn = void(__fastcall*)(void* renderer, void* stack, float partial);
    SetupCameraFn oSetupCamera;
    void __fastcall hkSetupCamera(void* renderer, void* stack, float partial)
    {
        const uintptr_t p = State::freelook ? Game::LocalPlayer() : 0;
        float saved[4];
        if (!p || !Game::Read(p + 0xB8, saved))
        {
            oSetupCamera(renderer, stack, partial);
            World::CameraSetup(stack); // also the camera for World:: drawing and labels
            return;
        }
        float* rot = reinterpret_cast<float*>(p + 0xB8);
        const float dp = State::freelookPitch, dy = State::freelookYaw;
        rot[0] = std::clamp(saved[0] + dp, -90.f, 90.f);
        rot[1] = saved[1] + dy;
        rot[2] = std::clamp(saved[2] + dp, -90.f, 90.f);
        rot[3] = saved[3] + dy;
        oSetupCamera(renderer, stack, partial);
        memcpy(rot, saved, sizeof saved);
        World::CameraSetup(stack);
    }
}

Module* CreateFreelook()
{
    auto* m = new Freelook();
    uint8_t* setupCamera = Modules::FindPattern("48 8B C4 53 56 57 48 81 EC D0 00 00 00 0F 29 70 D8 41 B0 01 0F 29 78 C8 0F 28 CA C6 42 18 01");
    m->available = setupCamera && Hook(setupCamera, &hkSetupCamera, reinterpret_cast<void**>(&oSetupCamera), "camera setup");
    return m;
}
