// Camera hooks shared by several modules (see camera.h).
#include "camera.h"
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    std::atomic<DWORD> s_renderThread = 0;

    using GetFovFn = float(__fastcall*)(void* self, float partialTick, bool useFovSetting);
    GetFovFn oGetFov;
    bool s_fovHooked = false, s_turnHooked = false;

    float __fastcall hkGetFov(void* self, float partialTick, bool useFovSetting)
    {
        // getFov multiplies the FOV setting by lerp(GameRenderer +0x127C, +0x1278, partial): the
        // smoothed FOV modifier (sprinting, speed / slowness, bow pull). Static FOV pins it to 1 for
        // the call; underwater and dying still change the FOV.
        float* modifier = reinterpret_cast<float*>(static_cast<uint8_t*>(self) + 0x1278);
        float saved[2];
        const bool pin = useFovSetting && Camera::staticFov && *Camera::staticFov;
        if (pin) saved[0] = modifier[0], saved[1] = modifier[1], modifier[0] = modifier[1] = 1.f;
        float fov = oGetFov(self, partialTick, useFovSetting);
        if (pin) modifier[0] = saved[0], modifier[1] = saved[1];
        Game::SetGameRenderer(self);
        s_renderThread = GetCurrentThreadId();
        if (useFovSetting) // the world camera; the held item uses a fixed FOV and stays untouched
        {
            if (Camera::fovChanger) fov = Camera::fovChanger->FilterFov(fov);
            if (Camera::zoom) fov = Camera::zoom->FilterFov(fov);
            State::cameraFov = fov; // motion blur converts rotation to screen motion with this
        }
        return fov;
    }

    // Options::getSensitivity(InputMode) @ 0x140487400. The camera turns by
    //   f = (sens * 0.6 + 0.2)^3 * 9600 * accumulatedMouseDelta   (floats, every frame),
    // so to scale turning by k exactly, return s' with (s'*0.6 + 0.2) = (s*0.6 + 0.2) * cbrt(k).
    using GetSensitivityFn = float(__fastcall*)(void* options, int inputMode);
    GetSensitivityFn oGetSensitivity;
    float __fastcall hkGetSensitivity(void* options, int inputMode)
    {
        const float s = oGetSensitivity(options, inputMode);
        const float k = State::mouseScale;
        if (k >= 0.999f) return s;
        return ((s * 0.6f + 0.2f) * std::cbrt(k) - 0.2f) / 0.6f;
    }

    // Camera turn (LocalPlayer input) @ 0x140351C30: each frame it turns by the mouse movement
    // accumulated since the last frame (floats at this+0x1C0 / +0x1C4) and resets it. Smooth camera
    // collects that movement as "pending" and hands the game an eased share of it per frame, so
    // nothing is lost: when smoothing stops, the remainder is delivered quickly (not dropped).
    using TurnFn = void(__fastcall*)(void* self, float a, void* a3, void* a4);
    TurnFn oTurn;
    float s_pendingX = 0.f, s_pendingY = 0.f;
    LARGE_INTEGER s_lastTurn = {};

    void __fastcall hkTurn(void* self, float a, void* a3, void* a4)
    {
        float* acc = reinterpret_cast<float*>(static_cast<uint8_t*>(self) + 0x1C0);
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        const float dt = s_lastTurn.QuadPart ? std::clamp(float(now.QuadPart - s_lastTurn.QuadPart) / freq.QuadPart, 0.f, 0.1f) : 0.f;
        s_lastTurn = now;

        float rate = std::max(State::zoomSmoothing.load(), State::cinematicSmoothing.load());
        const bool pending = std::fabs(s_pendingX) + std::fabs(s_pendingY) > 0.01f;
        if (rate <= 0.f && pending) rate = 30.f; // smoothing just ended: let the remainder flow out fast
        if (rate > 0.f)
        {
            s_pendingX += acc[0];
            s_pendingY += acc[1];
            const float share = 1.f - std::exp(-rate * dt);
            acc[0] = s_pendingX * share;
            acc[1] = s_pendingY * share;
            s_pendingX -= acc[0];
            s_pendingY -= acc[1];
        }
        else if (s_pendingX != 0.f || s_pendingY != 0.f)
        {
            acc[0] += s_pendingX; // tiny leftover: deliver it directly
            acc[1] += s_pendingY;
            s_pendingX = s_pendingY = 0.f;
        }
        // Freelook: turn the camera rotation (player rotation + offset) so the game's own pitch clamp
        // applies to it, take the change as the new offset and put the player's rotation back. The
        // game's turn moves the previous-tick rotation (+0xC0) by the same amount, so restore all four.
        const uintptr_t player = State::freelook ? Game::LocalPlayer() : 0;
        float before[4] = {};
        if (player && Game::Read(player + 0xB8, before)) // pitch, yaw, prev pitch, prev yaw
        {
            float* rot = reinterpret_cast<float*>(player + 0xB8);
            const float camPitch = std::clamp(before[0] + State::freelookPitch, -90.f, 90.f), camYaw = before[1] + State::freelookYaw;
            rot[0] = camPitch;
            rot[1] = camYaw;
            oTurn(self, a, a3, a4);
            State::freelookPitch = rot[0] - before[0];
            State::freelookYaw = rot[1] - before[1];
            memcpy(rot, before, sizeof before);
            return;
        }
        oTurn(self, a, a3, a4);
        // Render profiler's turn benchmark: yaw and previous-tick yaw move together (no interpolation jump).
        if (const float rate = State::benchYawRate; rate != 0.f)
            if (const uintptr_t p = Game::LocalPlayer())
            {
                float* rot = reinterpret_cast<float*>(p + 0xB8); // pitch, yaw, prev pitch, prev yaw
                const float step = rate * (Camera::benchFrame > 0.f ? Camera::benchFrame : dt);
                rot[1] += step;
                rot[3] += step;
            }
    }
}

namespace Camera
{
    void Install()
    {
        uint8_t* getFov = Modules::FindPattern(
            "48 89 5C 24 10 57 48 83 EC 40 0F 29 74 24 30 48 8B F9 F3 0F 10 35 ?? ?? ?? ?? 0F 29 7C 24 20 0F 28 F9 45 84 C0 0F 84");
        // getFov+0x2B: mov r8, [rip+rel32] loads the options map header (std::map<OptionID, Option*>).
        if (getFov && getFov[0x2B] == 0x4C && getFov[0x2C] == 0x8B && getFov[0x2D] == 0x05)
        {
            int32_t rel = *reinterpret_cast<int32_t*>(getFov + 0x2E);
            Game::SetOptionsMap(reinterpret_cast<uint8_t**>(getFov + 0x2B + 7 + rel));
        }
        uint8_t* getSensitivity = Modules::FindPattern(
            "80 39 00 44 8B C2 48 8B 15 ?? ?? ?? ?? 48 8B C2 48 8B 4A 08 74 53 80 79 19 00 75 2D");
        Hook(getSensitivity, &hkGetSensitivity, reinterpret_cast<void**>(&oGetSensitivity), "Options::getSensitivity");
        uint8_t* turn = Modules::FindPattern("4C 8B DC 53 48 83 EC 60 48 8B D9 45 0F 29 43 C8 48 8B 49 30 44 0F 28 C1 48 8B 41 30 48 8B 80 68 01 00 00");
        s_turnHooked = Hook(turn, &hkTurn, reinterpret_cast<void**>(&oTurn), "camera turn");
        s_fovHooked = Hook(getFov, &hkGetFov, reinterpret_cast<void**>(&oGetFov), "GameRenderer::getFov");
    }
    bool ThirdPerson() { return ModuleUtil::Perspective() != 0; }
    bool FovHooked() { return s_fovHooked; }
    bool TurnHooked() { return s_turnHooked; }
    DWORD RenderThread() { return s_renderThread; }
}
