// Third Person Nametag: the game's own name tag above your own player. LevelRendererPlayer::extractNameTags collects the tags of all
// actors and leaves one out: `if (actor == client->getLocalPlayer()) continue`. In third person that jump is taken out, so your
// tag goes the way of everybody else's: name, colors, server text, distance and drawing are the game's.
// In first person the check stays: the tag would hang above the camera.
#include "common.h"
#include "camera.h"
#include "sigs.h"

namespace
{
    class ThirdPersonNametag : public Module
    {
    public:
        ThirdPersonNametag() : Module("Third Person Nametag", "See your own name tag in third person, like others see it", Category::Render)
        {
            uint8_t* at = Sigs::Resolve(Sigs::NameTagOwnPlayer);
            m_jump = at ? at + Sigs::kNameTagOwnPlayerJump : nullptr;
            available = m_jump != nullptr;
        }
        void OnFrame() override { Show(Camera::ThirdPerson()); }
        void OnDisable() override { Show(false); }

    private:
        uint8_t* m_jump = nullptr;
        bool m_shown = false;
        void Show(bool on)
        {
            if (on == m_shown || !m_jump) return;
            m_shown = on;
            Modules::WriteBytes(m_jump, on ? std::vector<uint8_t>{0x66, 0x90} : std::vector<uint8_t>{0x74, 0xDA}); // nop / je next actor
        }
    };
}

Module* CreateThirdPersonNametag() { return new ThirdPersonNametag(); }
