// Movement modules (1.26). The local player's MoveInputComponent (ECS, ecs.h) holds the movement keys
// as the input system saw them this tick (rawInputState: sneakDown, sprintDown, up = forward, ...).
// ClientInputUpdateSystemInternal::tickUpdateClientInput (once per tick, game thread) rebuilds that
// state from the keys; right after it the forced flags are set, so the movement code that runs next
// sees them as held. The next tick starts from the real keys again.
// Sprinting latches in the game (it keeps going while you move forward, like after letting go of the
// sprint key), so when forcing it stops, the key and the sprinting output are held off for a few ticks.
#include "movement.h"
#include "hudstyle.h"
#include "ecs.h"
#include "sigs.h"

namespace
{
    using namespace ModuleUtil;

    bool InWorld() { return !State::gameCursorVisible && !State::open; }

    // Press the key once to toggle the action on, again to toggle it off.
    class ToggleModule : public StyledHud
    {
    public:
        ToggleModule(const char* name, const char* desc, const char* hudLabel, int defaultKey)
            : StyledHud(name, desc, Category::Movement), label(hudLabel)
        {
            hud = true;
            settings.push_back(Setting::MakeKey("Toggle key", defaultKey));
            settings.push_back(Setting::MakeToggle("Show status on HUD", true));
            settings.push_back(Setting::MakeChoice("Status text", 0, {"Toggled", "ON", "Active"}).Under(1));
            AddStyle();
        }
        bool SettingVisible(int i) const override { return i < 2 || settings[1].on; }
        void OnFrame() override
        {
            const int k = settings[0].key;
            const bool down = k > 0 && k < 256 && State::keyDown[k];
            if (down && !wasDown && InWorld()) toggled = !toggled;
            wasDown = down;
        }
        void OnDisable() override { toggled = false; }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            if (!settings[1].on || (!toggled && !preview)) return {0, 0};
            static const char* kTexts[] = {"Toggled", "ON", "Active"};
            return Pill(dl, pos, label, kTexts[std::clamp(settings[2].choice, 0, 2)]);
        }
        bool Active() const { return enabled && toggled; }

    private:
        const char* label;
        bool wasDown = false;
        std::atomic<bool> toggled = false;
    };

    class AutoSprint : public Module
    {
    public:
        AutoSprint() : Module("Auto Sprint", "Always sprint while moving forward", Category::Movement) {}
    };

    ToggleModule* s_sneak;
    ToggleModule* s_sprint;
    AutoSprint* s_autoSprint;

    int s_stopSprintTicks = 0;
    bool s_wasForcingSprint = false;

    void Force(Game::MoveInputComponent* input)
    {
        Game::MoveInputState& raw = input->rawInputState;
        static bool walked = false;
        if (Movement::debugWalk) raw.up = walked = true;
        else if (walked) raw.up = walked = false; // the game keeps it until the real key is let go
        if (s_sneak && s_sneak->Active())
        {
            // Letting go of the real key leaves a "released" edge in this tick's state, which stood the
            // player up for a tick: the held key is kept continuous in both the raw and processed state.
            for (Game::MoveInputState* st : {&raw, &input->inputState})
            {
                st->sneakDown = st->sneakInputCurrentlyDown = true;
                st->sneakInputWasReleased = false;
            }
            input->sneaking = true;
        }
        const bool forward = raw.up || raw.upLeft || raw.upRight;
        const bool sprint = (s_sprint && s_sprint->Active()) || (s_autoSprint && s_autoSprint->enabled && forward);
        if (sprint) raw.sprintDown = true;
        else if (s_wasForcingSprint) s_stopSprintTicks = 3;
        s_wasForcingSprint = sprint;
        if (s_stopSprintTicks > 0)
        {
            --s_stopSprintTicks;
            raw.sprintDown = false;
            input->sprinting = false;
        }
    }

    using TickInputFn = void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                          uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
    TickInputFn oTickInput;
    void __fastcall hkTickInput(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8,
                                uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12, uintptr_t a13, uintptr_t a14, uintptr_t a15, uintptr_t a16,
                                uintptr_t a17, uintptr_t a18)
    {
        oTickInput(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16, a17, a18);
        if (auto* input = Game::TryGet<Game::MoveInputComponent>(Game::LocalPlayer())) Force(input);
    }
}

namespace Movement
{
    std::atomic<bool> debugWalk = false;
}

std::vector<Module*> CreateMovementModules()
{
    s_sneak = new ToggleModule("Toggle Sneak", "Press your sneak key once to keep sneaking", "SNEAK", VK_LSHIFT);
    s_sprint = new ToggleModule("Toggle Sprint", "Press your sprint key once to keep sprinting", "SPRINT", VK_LCONTROL);
    s_autoSprint = new AutoSprint();
    const bool hooked = Hook(Sigs::Resolve(Sigs::TickUpdateClientInput), &hkTickInput, reinterpret_cast<void**>(&oTickInput), "tickUpdateClientInput");
    s_sneak->available = s_sprint->available = s_autoSprint->available = hooked;
    return {s_sneak, s_sprint, s_autoSprint};
}
