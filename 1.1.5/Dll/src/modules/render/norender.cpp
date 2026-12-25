// No Render: weather (Weather::tick @0x140C7F360), fog (FOG_CONTROL shader constant), on-fire overlay
// (screen-effect renderer @0x14058D4F0) and the local player's own flame/smoke particles. Sun/moon, stars and clouds: hooks in world/skybox.cpp (SkyHooks::Hide).
#include "common.h"
#include "fogcontrol.h"

namespace SkyHooks
{
    void Hide(bool sunMoon, bool stars, bool clouds); // modules/world/skybox.cpp (owns the sky hooks)
}

// Weather Changer (world/weatherchanger.cpp) sets the client weather through the same tick hook.
namespace WeatherHooks
{
    std::atomic<float> s_rain = -1.f, s_lightning = -1.f; // < 0 = no override
    std::atomic<bool> s_snow = false;
    bool s_hooked = false, s_snowHooked = false;
    bool Available() { return s_hooked; }
    bool SnowAvailable() { return s_snowHooked; }
    void SetSnow(bool snow) { s_snow = snow; }
    void Set(float rain, float lightning)
    {
        s_rain = rain;
        s_lightning = lightning;
    }
}

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ No Render
    // Weather: Weather::tick hook below zeroes the client-side weather's rain/lightning levels.
    //   Weather fields: rain prev/cur/target +0x2C/+0x30/+0x34, lightning +0x38/+0x3C/+0x40,
    //   dimension +0x50 -> level +0x38, Level+0x1830 = client-side flag (tick only saves on the server).
    // Fog: FogControl (modules/render/fog.cpp) owns the FOG_CONTROL redirect.
    // Fire: screen-effect renderer @ 0x14058D4F0 draws the on-fire overlay when entity->isOnFire()
    //   (vtable +0x260) is true, translated by a Y offset loaded from a shared -0.2 constant.
    //   No fire: that one call site returns false. Low fire: the offset load points at our own float.
    class NoRender : public Module
    {
    public:
        NoRender() : Module("No Render", "Hide weather, fog, the sun, moon, stars, clouds and the fire overlay", Category::Render)
        {
            settings.push_back(Setting::MakeToggle("No weather", true));
            settings.push_back(Setting::MakeToggle("No fog", false));
            settings.push_back(Setting::MakeChoice("Fog mode", 0, {"Remove", "Reduce"}).Under(1));
            settings.push_back(Setting::MakeChoice("Fire overlay", 1, {"Vanilla", "Low fire", "No fire"}));
            settings.push_back(Setting::MakeSlider("Low fire height", 50.f, 0.f, 100.f, "%.0f%%").Under(3, 1));
            settings.push_back(Setting::MakeToggle("No sun and moon", false));
            settings.push_back(Setting::MakeToggle("No stars", false));
            settings.push_back(Setting::MakeToggle("No clouds", false));

            // isOnFire() call in the screen-effect renderer: FF 90 60 02 00 00 (call [rax+0x260]).
            if (uint8_t* p = Modules::FindPattern("49 8B 06 49 8B CE FF 90 60 02 00 00 84 C0 0F 84")) fireCall = p + 6;
            // movss xmm0, [rip+rel32] loading the overlay's -0.2 Y offset.
            if (uint8_t* p = Modules::FindPattern("48 8B CB E8 ?? ?? ?? ?? C7 45 B8 00 00 00 00 F3 0F 10 05")) fireOffsetLoad = p + 15;
            if (fireOffsetLoad) fireCave = FindCave(fireOffsetLoad);
            Log("norender: fire call %p, fire offset %p (cave %p)", fireCall, fireOffsetLoad, fireCave);
        }
        bool WeatherActive() const { return enabled && settings[0].on; }
        int FireMode() const { return enabled ? settings[3].choice : 0; } // 0 vanilla, 1 low, 2 none

        void OnFrame() override
        {
            if (settings[1].on) FogControl::NoFog(settings[2].choice == 1 ? 2 : 1);
            SetFire(settings[3].choice);
            if (fireMode == 1 && fireCave)
                *reinterpret_cast<float*>(fireCave) = -0.2f - settings[4].value / 100.f * 0.5f; // -0.2 (vanilla) .. -0.7
            SkyHooks::Hide(settings[5].on, settings[6].on, settings[7].on);
        }
        void OnDisable() override
        {
            SetFire(0);
            SkyHooks::Hide(false, false, false);
        }

    private:
        // ---- fire overlay
        // A few int3 padding bytes between functions near the instruction: room for our float that
        // a rip-relative load can reach. Never executed.
        static uint8_t* FindCave(uint8_t* from)
        {
            for (uint8_t* p = from; p < from + 0x100000; ++p)
                if (!(reinterpret_cast<uintptr_t>(p) & 3) && p[0] == 0xCC && p[1] == 0xCC && p[2] == 0xCC && p[3] == 0xCC &&
                    p[4] == 0xCC && p[5] == 0xCC && p[6] == 0xCC && p[7] == 0xCC)
                {
                    DWORD old;
                    if (VirtualProtect(p, 4, PAGE_EXECUTE_READWRITE, &old)) return p;
                    return nullptr;
                }
            return nullptr;
        }
        void SetFire(int mode)
        {
            if (mode == fireMode) return;
            // Undo the current mode.
            if (fireMode == 2 && fireCall) Modules::WriteBytes(fireCall, {0xFF, 0x90, 0x60, 0x02, 0x00, 0x00});
            if (fireMode == 1 && fireOffsetLoad)
            {
                WriteRel(savedRel);
                if (fireCave) memset(fireCave, 0xCC, 4); // give the padding back
            }
            // Apply the new one.
            if (mode == 2 && fireCall) Modules::WriteBytes(fireCall, {0x31, 0xC0, 0x90, 0x90, 0x90, 0x90}); // xor eax,eax
            if (mode == 1 && fireOffsetLoad && fireCave)
            {
                savedRel = *reinterpret_cast<int32_t*>(fireOffsetLoad + 4);
                *reinterpret_cast<float*>(fireCave) = -0.2f;
                WriteRel(static_cast<int32_t>(fireCave - (fireOffsetLoad + 8)));
            }
            fireMode = mode;
        }
        void WriteRel(int32_t rel)
        {
            const uint8_t* b = reinterpret_cast<const uint8_t*>(&rel);
            Modules::WriteBytes(fireOffsetLoad + 4, {b[0], b[1], b[2], b[3]});
        }

        uint8_t *fireCall = nullptr, *fireOffsetLoad = nullptr, *fireCave = nullptr;
        int32_t savedRel = 0;
        int fireMode = 0; // currently applied: 0 vanilla, 1 low, 2 none
    };

    NoRender* s_noRender;

    // MobFlameParticle::tick (vtable slot 2): burning entities wear a flame particle that follows them
    // (entity runtime id at particle+0x128, lifetime +0x0C). In first person the local player's own
    // flames surround the camera. Low fire and No fire both remove the local player's particle
    // (the screen overlay is handled separately: lowered for Low fire, hidden for No fire).
    using ParticleTickFn = void(__fastcall*)(uint8_t* particle);
    ParticleTickFn oFlameTick;
    void __fastcall hkFlameTick(uint8_t* particle)
    {
        oFlameTick(particle);
        const int mode = s_noRender ? s_noRender->FireMode() : 0;
        if (!mode) return;
        const uintptr_t me = Game::LocalPlayer();
        int64_t owner = -1, myId = 0;
        if (!me || !Game::Read(reinterpret_cast<uintptr_t>(particle) + 0x128, owner) || owner == -1 || !Game::Read(me + 0x70, myId) ||
            owner != myId)
            return;
        *reinterpret_cast<int*>(particle + 0x0C) = 0; // lifetime 0: the game removes it
    }

    // SmokeParticle tick (vtable slot 2, possibly shared with other particle types, so the exact
    // vtable is checked): while the local player burns, smoke near them is removed with Low/No fire.
    // Particle position +0xE4/+0xE8/+0xEC (same base layout as the flame particle).
    void** s_smokeVTable;
    ParticleTickFn oSmokeTick;
    void __fastcall hkSmokeTick(uint8_t* particle)
    {
        oSmokeTick(particle);
        if (!s_noRender || !s_noRender->FireMode() || *reinterpret_cast<void***>(particle) != s_smokeVTable) return;
        const uintptr_t me = Game::LocalPlayer();
        int fireTicks = 0;
        Game::Vec3 eye{};
        if (!me || !Game::Read(me + 0x1E4, fireTicks) || !Game::Read(me + 0x88, eye)) return;
        using IsOnFireFn = bool(__fastcall*)(uintptr_t);
        const bool burning = fireTicks > 0 || (*reinterpret_cast<IsOnFireFn**>(me))[0x260 / 8](me);
        if (!burning) return;
        const float* p = reinterpret_cast<float*>(particle + 0xE4);
        const float dx = p[0] - eye.x, dz = p[2] - eye.z, dy = p[1] - (eye.y - 1.62f); // relative to the feet
        if (dx * dx + dz * dz < 2.5f * 2.5f && dy > -1.f && dy < 4.f)
            *reinterpret_cast<int*>(particle + 0x0C) = 0;
    }

    using WeatherTickFn = void(__fastcall*)(void*, void*, void*, void*);
    WeatherTickFn oWeatherTick;
    void __fastcall hkWeatherTick(void* weather, void* a2, void* a3, void* a4)
    {
        oWeatherTick(weather, a2, a3, a4);
        const float rain = WeatherHooks::s_rain, lightning = WeatherHooks::s_lightning;
        const bool changer = rain >= 0.f; // Weather Changer wins over No weather
        if (!changer && (!s_noRender || !s_noRender->WeatherActive())) return;
        const uintptr_t w = reinterpret_cast<uintptr_t>(weather);
        uintptr_t dimension = 0, level = 0;
        uint8_t clientSide = 0;
        if (!Game::Read(w + 0x50, dimension) || !dimension || !Game::Read(dimension + 0x38, level) || !level ||
            !Game::Read(level + 0x1830, clientSide))
            return;
        static std::atomic<int> logged = 0;
        if (logged.fetch_add(1) < 2) Log("noweather: weather %p client=%d", weather, clientSide);
        if (!clientSide) return; // never touch the singleplayer server's real weather
        float* f = reinterpret_cast<float*>(w + 0x2C);
        f[0] = f[1] = changer ? rain : 0.f;                     // rain previous/current (renderer lerps these)
        f[3] = f[4] = changer ? std::max(lightning, 0.f) : 0.f; // lightning previous/current (+0x38/+0x3C)
    }
}

namespace
{
    // WeatherRenderer amounts 0x1405C5810 (renderer, float rainLevel, const BlockPos* center), called from
    // WeatherRenderer::tick 0x1405C42F0: samples the 9 biomes around the camera and adds each one's downfall
    // (+0xA4) x level to rain +0x132C, or to snow +0x1330 when its temperature (+0xA0) is <= 0.15 (only
    // biomes with precipitation, +0xE0). The rain/snow draw levels +0x10C/+0x114 ease toward these and the
    // two passes in 0x1405C4BC0 draw the weather texture's rain/snow rows without per-column biome checks,
    // so moving the rain amount into snow turns all rain into snowfall.
    using WeatherAmountsFn = void(__fastcall*)(uintptr_t, float, const int*);
    WeatherAmountsFn oWeatherAmounts;
    float s_hiddenRain = -1.f; // >= 0 while hkRainTick hides the rain level (game thread only)
    void __fastcall hkWeatherAmounts(uintptr_t renderer, float level, const int* center)
    {
        if (s_hiddenRain >= 0.f) level = s_hiddenRain; // the caller passes Weather +0x2C, zeroed below
        oWeatherAmounts(renderer, level, center);
        if (!WeatherHooks::s_snow) return;
        float* amount = reinterpret_cast<float*>(renderer + 0x132C); // [0] rain, [1] snow
        float total = amount[0] + amount[1];
        if (total <= 0.f && level > 0.f) total = 9.f * 0.5f * level; // dry biomes (desert): average downfall
        amount[0] = 0.f;
        amount[1] = total;
    }
}

namespace
{
    // LevelRenderer rain tick 0x1405B4BF0 (lr): first 0x1405AC190 (lr) = rain level from Weather (lr +0x688
    // dimension -> +0x188, +0x2C/+0x30) -> WeatherRenderer::tick, then (level > 0) rain splash particles at
    // random spots around the camera, counting hits in lr +0x408 (reset with the 8-byte write at +0x404) with the
    // last spot at +0x3FC; then "ambient.weather.rain" plays there when +0x408 >= 1. Snow must stay silent and
    // splash-free, so in Snow mode the Weather rain level reads 0 for this call (no splashes, no sound) while
    // the weather renderer still gets the real level through hkWeatherAmounts. Restored right after.
    using RainTickFn = void(__fastcall*)(uintptr_t);
    RainTickFn oRainTick;
    void __fastcall hkRainTick(uintptr_t lr)
    {
        uintptr_t dimension = 0, weather = 0;
        if (!WeatherHooks::s_snow || !Game::Read(lr + 0x688, dimension) || !dimension ||
            !Game::Read(dimension + 0x188, weather) || !weather)
            return oRainTick(lr);
        float* rain = reinterpret_cast<float*>(weather + 0x2C); // previous, current
        const float prev = rain[0], cur = rain[1];
        s_hiddenRain = prev;
        rain[0] = rain[1] = 0.f;
        *reinterpret_cast<int*>(lr + 0x408) = 0; // stale splash count would replay the sound
        oRainTick(lr);
        rain[0] = prev;
        rain[1] = cur;
        s_hiddenRain = -1.f;
    }
}

Module* CreateNoRender()
{
    s_noRender = new NoRender(); // each part (weather/fog/fire) checks its own availability
    uint8_t* weatherTick = Modules::FindPattern(
        "40 53 48 83 EC 20 48 8B 51 50 48 8B D9 80 BA 32 01 00 00 00 0F 84 ?? ?? ?? ?? F3 0F 10 41 3C");
    WeatherHooks::s_hooked = Hook(weatherTick, &hkWeatherTick, reinterpret_cast<void**>(&oWeatherTick), "Weather::tick");
    uint8_t* weatherAmounts = Modules::FindPattern(
        "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 50 0F 10 81 2C 13 00 00 33 C0 49 8B E8");
    uint8_t* rainTick = Modules::FindPattern("48 8B C4 55 41 56 41 57 48 8D 68 A1 48 81 EC F0 00 00 00 48 C7 45 DF FE FF FF FF 48 89 58 10");
    WeatherHooks::s_snowHooked = Hook(weatherAmounts, &hkWeatherAmounts, reinterpret_cast<void**>(&oWeatherAmounts), "WeatherRenderer amounts") &&
                                 Hook(rainTick, &hkRainTick, reinterpret_cast<void**>(&oRainTick), "LevelRenderer rain tick");
    if (void** flame = Game::FindVTable(".?AVMobFlameParticle@@"))
        Hook(flame[2], &hkFlameTick, reinterpret_cast<void**>(&oFlameTick), "MobFlameParticle::tick");
    if ((s_smokeVTable = Game::FindVTable(".?AVSmokeParticle@@")))
        Hook(s_smokeVTable[2], &hkSmokeTick, reinterpret_cast<void**>(&oSmokeTick), "SmokeParticle::tick");
    return s_noRender;
}
