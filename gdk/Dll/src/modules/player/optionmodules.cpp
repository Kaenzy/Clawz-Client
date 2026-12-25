// Static FOV: on 1.26 this is a game option, held at "off" while the module is enabled
// (the player's own value comes back when it is turned off).
//   Static FOV:  gfx_field_of_view_toggle ("FOV can be altered by gameplay": sprint, speed, bows) = false
#include "common.h"
#include "options.h"

namespace
{
    template <class T>
    class OptionModule : public Module
    {
    public:
        OptionModule(const char* name, const char* desc, Category cat, int id, T value) : Module(name, desc, cat), m_option{id, value} {}
        void OnFrame() override { m_option.Apply(); }
        void OnDisable() override { m_option.Restore(); }

    private:
        GameOptions::Held<T> m_option;
    };
}

Module* CreateStaticFov()
{
    return new OptionModule<bool>("Static FOV", "Sprinting, speed effects and bows don't change your FOV", Category::Player,
                                  GameOptions::kFovToggle, false);
}
