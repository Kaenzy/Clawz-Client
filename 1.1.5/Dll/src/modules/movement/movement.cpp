// Movement modules. MoveInputHandler (1.1.5) keeps "button held" flags bound to input buttons:
// jump +0x61, sneak +0x62, sprint +0x63, forward +0x65, back +0x66, left +0x67, right +0x68,
// forward-left +0x69, forward-right +0x6A. Its tick (vtable slot 1, (this, LocalPlayer*)) turns them
// into movement (sneak +0x62 -> output +0x40, sprint +0x63 -> output +0x41). We force the flags for
// the duration of the tick and restore the real ones afterwards, so the game's key state stays intact.
#include "movement.h"
#include "game.h"
#include "menu.h"
#include "modules.h"
#include "state.h"
#include "theme.h"
#include "MinHook.h"
#include <algorithm>
#include <cmath>

namespace
{
    bool InWorld() { return !State::gameCursorVisible && !State::open; }

    // Press the game's key once to toggle the action on, again to toggle it off.
    class ToggleModule : public Module
    {
    public:
        ToggleModule(const char* name, const char* desc, const char* hudLabel, int defaultKey)
            : Module(name, desc, Category::Movement), label(hudLabel)
        {
            hud = true;
            settings.push_back(Setting::MakeKey("Toggle key", defaultKey));
            settings.push_back(Setting::MakeToggle("Show status on HUD", true));
        }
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
            return Theme::HudPill(dl, pos, label, "Toggled");
        }
        bool Active() const { return enabled && toggled; }

    private:
        const char* label;
        bool wasDown = false;
        bool toggled = false;
    };

    class AutoSprint : public Module
    {
    public:
        AutoSprint() : Module("Auto Sprint", "Always sprint while moving forward", Category::Movement) {}
    };

    // Anti-AFK, fake moving: every "Every" seconds of you being idle, the server is told you stepped into
    // the next block (just across the nearest block edge into free space) or back, so AFK plugins that
    // compare your block now and then see you move. Your client never moves: only the packet changes.
    // LocalPlayer::sendPosition 0x1404AFCD0 (player) builds MovePlayerPacket from getPos (+0x88, the eye
    // position) and rotation (+0xB8 pitch, +0xBC yaw, +0xE60 head yaw), sends it and stores the sent
    // state at *(+0x110); every tick the game compares the real state with that and calls sendPosition
    // when they differ. While the fake position stands, those calls are skipped (hooked); any real
    // movement, turn or key ends it and the game sends the real position again by itself.
    using SendPositionFn = void(__fastcall*)(uint8_t* player);
    SendPositionFn oSendPosition;
    using GetBlockFn = uint8_t*(__fastcall*)(void* region, uint8_t* out, const int* pos);
    GetBlockFn s_getBlock;

    class AntiAfk : public Module
    {
    public:
        AntiAfk() : Module("Anti-AFK", "Fakes small steps for the server while you're idle; your screen doesn't move", Category::Misc)
        {
            warning = "Might not work on every server";
            settings.push_back(Setting::MakeSlider("Every", 30.f, 10.f, 120.f, "%.0f s")
                                   .Desc("A fake step to the next block and back, only after this long without you moving"));
        }

        bool Faking() const { return m_faking; }

        // Start of the local player's tick (game thread, 20 per second). Not MoveInputHandler::tick: that
        // one stops while the window is unfocused (alt-tabbed = exactly when you're AFK). Idle = position
        // and rotation unchanged (movement keys move you, so they count too).
        void Tick(uint8_t* player)
        {
            if (!oSendPosition || !player) return;
            const uint64_t now = GetTickCount64();
            bool active = false;
            float state[5];
            memcpy(state, player + 0x88, 12);
            memcpy(state + 3, player + 0xB8, 8);
            // Position: more than a hundredth of a block from where idling started (standing still
            // jitters a little); rotation: any change.
            for (int i = 0; i < 3; ++i) active |= std::fabs(state[i] - m_anchor[i]) > 0.01f;
            for (int i = 3; i < 5; ++i) active |= state[i] != m_last[i];
            memcpy(m_last, state, sizeof state);
            if (active || !m_idleSince) memcpy(m_anchor, state, sizeof m_anchor);
            if (active || !m_idleSince)
            {
                m_idleSince = now;
                m_faking = false; // the game resends the real position itself (it differs from the sent one)
                return;
            }
            if (now - m_idleSince < uint64_t(settings[0].value * 1000.f)) return;
            m_idleSince = now;

            if (m_faking) // step back: the real position
            {
                m_faking = false;
                oSendPosition(player);
                return;
            }
            float step[2];
            if (!FreeStep(player, step)) return;
            float* pos = reinterpret_cast<float*>(player + 0x88);
            const float x = pos[0], z = pos[2];
            pos[0] += step[0], pos[2] += step[1];
            oSendPosition(player);
            pos[0] = x, pos[2] = z;
            m_faking = true;
        }
        void OnDisable() override { m_idleSince = 0, m_faking = false; }

    private:
        // The shortest x or z move across the nearest block edge into a free 1x2 space.
        bool FreeStep(uint8_t* player, float out[2])
        {
            void* region = nullptr;
            if (!s_getBlock || !Game::Read(reinterpret_cast<uintptr_t>(player) + 0xD8, region) || !region) return false;
            const float* pos = reinterpret_cast<const float*>(player + 0x88);
            const int feetY = int(std::floor(pos[1] - 1.62f + 0.01f));
            struct Option { float dist; int axis, dir; } options[4];
            for (int a = 0; a < 2; ++a)
            {
                const float v = pos[a * 2];
                options[a * 2] = {v - std::floor(v), a, -1};
                options[a * 2 + 1] = {std::floor(v) + 1.f - v, a, 1};
            }
            std::sort(options, options + 4, [](const Option& l, const Option& r) { return l.dist < r.dist; });
            for (const Option& o : options)
            {
                const float d = (o.dist + 0.1f) * o.dir;
                const float nx = pos[0] + (o.axis == 0 ? d : 0.f), nz = pos[2] + (o.axis == 1 ? d : 0.f);
                const int bx = int(std::floor(nx)), bz = int(std::floor(nz));
                if (Passable(region, bx, feetY, bz) && Passable(region, bx, feetY + 1, bz))
                {
                    out[0] = o.axis == 0 ? d : 0.f, out[1] = o.axis == 1 ? d : 0.f;
                    return true;
                }
            }
            return false;
        }
        static bool Passable(void* region, int x, int y, int z)
        {
            const int p[3] = {x, y, z};
            uint8_t full[4] = {};
            s_getBlock(region, full, p);
            switch (full[0]) // air, tall grass, dead bush, flowers, double plant
            {
            case 0: case 31: case 32: case 37: case 38: case 175: return true;
            default: return false;
            }
        }

        uint64_t m_idleSince = 0;
        float m_last[5] = {}, m_anchor[3] = {};
        bool m_faking = false;
    };

    ToggleModule* s_sneak;
    ToggleModule* s_sprint;
    AutoSprint* s_autoSprint;
    AntiAfk* s_antiAfk;

    using MoveTickFn = void(__fastcall*)(uint8_t* self, void* player);
    MoveTickFn oMoveTick;
    void __fastcall hkMoveTick(uint8_t* handler, void* player)
    {
        const bool forward = handler[0x65] || handler[0x69] || handler[0x6A];
        const bool forceSneak = !handler[0x62] && s_sneak && s_sneak->Active();
        const bool forceSprint = !handler[0x63] && ((s_sprint && s_sprint->Active()) || (s_autoSprint && s_autoSprint->enabled && forward));
        if (forceSneak) handler[0x62] = 1;
        if (forceSprint) handler[0x63] = 1;
        const bool bench = State::benchForward && !handler[0x65]; // render profiler "fly" benchmark
        const bool benchSprint = bench && !handler[0x63];
        if (bench) handler[0x65] = 1;
        if (benchSprint) handler[0x63] = 1;
        oMoveTick(handler, player);
        // Give the game its own key state back (otherwise a forced flag would stick after toggling off).
        if (forceSneak) handler[0x62] = 0;
        if (forceSprint) handler[0x63] = 0;
        if (bench) handler[0x65] = 0;
        if (benchSprint) handler[0x63] = 0;
    }
}

namespace
{
    using PlayerTickFn = void(__fastcall*)(uint8_t* player);
    PlayerTickFn oPlayerTick;
    void (*s_tickListener)(uint8_t* player) = nullptr;
    void __fastcall hkPlayerTick(uint8_t* player)
    {
        if (s_tickListener && reinterpret_cast<uintptr_t>(player) == Game::LocalPlayer()) s_tickListener(player);
        if (s_antiAfk && s_antiAfk->enabled && reinterpret_cast<uintptr_t>(player) == Game::LocalPlayer()) s_antiAfk->Tick(player);
        oPlayerTick(player);
    }

    // While Anti-AFK's fake position stands, the game's own resends (the real position differs from the
    // sent one) are skipped.
    void __fastcall hkSendPosition(uint8_t* player)
    {
        if (s_antiAfk && s_antiAfk->enabled && s_antiAfk->Faking() && reinterpret_cast<uintptr_t>(player) == Game::LocalPlayer())
            return;
        oSendPosition(player);
    }
}

std::vector<Module*> CreateMovementModules()
{
    s_sneak = new ToggleModule("Toggle Sneak", "Press your sneak key once to keep sneaking", "SNEAK", VK_LSHIFT);
    s_sprint = new ToggleModule("Toggle Sprint", "Press your sprint key once to keep sprinting", "SPRINT", VK_LCONTROL);
    s_autoSprint = new AutoSprint();
    s_antiAfk = new AntiAfk();

    bool hooked = false;
    if (void** vtable = Game::FindVTable(".?AVMoveInputHandler@@"))
        hooked = MH_CreateHook(vtable[1], &hkMoveTick, reinterpret_cast<void**>(&oMoveTick)) == MH_OK && MH_EnableHook(vtable[1]) == MH_OK;
    Log("movement: MoveInputHandler::tick hook %s", hooked ? "installed" : "FAILED");
    // LocalPlayer::sendPosition (see AntiAfk): unique bytes 0x2C into the function. Block lookup = Block
    // Overlay's (renderHitSelect's getBlockAndData call).
    bool sendHooked = false;
    if (uint8_t* p = Modules::FindPattern("48 8B D9 C7 44 24 20 00 00 00 00 45 33 C9 44 0F B6 81 22 15 00 00"))
        sendHooked = MH_CreateHook(p - 0x2C, &hkSendPosition, reinterpret_cast<void**>(&oSendPosition)) == MH_OK && MH_EnableHook(p - 0x2C) == MH_OK;
    // (Pattern from +5: Block Overlay's hook replaces the first 5 bytes with a jump.)
    if (uint8_t* p = Modules::FindPattern("48 81 EC 88 00 00 00 0F 29 74 24 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 68 "
                                          "48 8B DA 48 8B F9 48 8B CB 48 8D 54 24 50 0F 28 F3 49 8B E8 E8"))
        s_getBlock = reinterpret_cast<GetBlockFn>(p + 0x34 + *reinterpret_cast<int32_t*>(p + 0x30));
    // LocalPlayer tick that compares and sends the position (0x1404AA600, LocalPlayer vtable slot 31).
    bool playerHooked = false;
    if (void** vtable = Game::FindVTable(".?AVLocalPlayer@@"))
        playerHooked = MH_CreateHook(vtable[31], &hkPlayerTick, reinterpret_cast<void**>(&oPlayerTick)) == MH_OK && MH_EnableHook(vtable[31]) == MH_OK;
    Log("movement: sendPosition hook %s, player tick hook %s, getBlock %p", sendHooked ? "installed" : "FAILED", playerHooked ? "installed" : "FAILED",
        reinterpret_cast<void*>(s_getBlock));
    s_sneak->available = s_sprint->available = s_autoSprint->available = hooked;
    s_antiAfk->available = sendHooked && playerHooked && s_getBlock;
    return {s_sneak, s_sprint, s_autoSprint, s_antiAfk};
}

// Game-thread callback once per LocalPlayer tick (same hook as Anti-AFK). Set before/after CreateMovementModules.
void PlayerTickListen(void (*fn)(uint8_t* player)) { s_tickListener = fn; }
