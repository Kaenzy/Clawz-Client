// Fullbright: raises the gamma option (OptionID 0x24) and its max, fading in.
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    class Fullbright : public Module
    {
    public:
        Fullbright() : Module("Fullbright", "See everything clearly, even in the dark", Category::Render)
        {
            settings.push_back(Setting::MakeSlider("Brightness", 10.f, 1.f, 15.f, "%.0f"));
            available = Find(true);
        }

        bool Recheck() override { return Find(false); }

        // The options map is filled while the game starts: injected before that, the option isn't there yet.
        bool Find(bool log)
        {
            uint8_t* opt = Game::FindOption(Game::kOptionGamma);
            float mn = 0, mx = 0, v = 0;
            const bool ok = opt && Game::Read(reinterpret_cast<uintptr_t>(opt) + 0x90, mn) &&
                        Game::Read(reinterpret_cast<uintptr_t>(opt) + 0x94, mx) &&
                        Game::Read(reinterpret_cast<uintptr_t>(opt) + 0x98, v) && mn >= 0.f && mx <= 2.f && v >= mn && v <= mx;
            if (log || ok) Log("fullbright: gamma option %p min=%.2f max=%.2f value=%.2f -> %s", opt, mn, mx, v, ok ? "ok" : "unexpected");
            if (ok) option = {opt};
            return ok;
        }

        // The gamma value is clamped to the option's max wherever it is read, so raise the max too.
        void OnEnable() override
        {
            savedMax = option.Max();
            savedValue = option.Value();
            current = savedValue;
        }
        void OnFrame() override
        {
            current = Approach(current, S(0).value, 20.f); // fade in instead of a hard jump
            option.Max() = std::max(savedMax, S(0).value);
            option.Value() = current;
        }
        void OnDisable() override
        {
            option.Value() = savedValue;
            option.Max() = savedMax;
        }

    private:
        FloatOption option{};
        float savedMax = 1.f, savedValue = 0.5f, current = 0.5f;
    };
}

Module* CreateFullbright() { return new Fullbright(); }
