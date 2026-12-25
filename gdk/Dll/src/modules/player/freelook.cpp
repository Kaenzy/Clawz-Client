// Freelook: while active, State::freelook makes the camera hook (camera.cpp, _updatePlayer) keep the
// player's rotation while the camera turns; third person is forced through Options::getPerspective.
#include "common.h"
#include "camera.h"

namespace
{
    using namespace ModuleUtil;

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
        void Apply(bool active)
        {
            if (active == m_active) return;
            m_active = active;
            // Third person only from first person; an existing third-person view stays as it is.
            Camera::forcePerspective = active && settings[0].on && Camera::Perspective() == 0 ? 1 : -1;
            State::freelook = active;
        }
    };
}

Module* CreateFreelook()
{
    auto* m = new Freelook();
    m->available = Camera::FreelookHooked();
    return m;
}
