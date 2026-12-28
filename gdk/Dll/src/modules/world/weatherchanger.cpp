// Weather Changer: client-side rain / thunderstorm levels. Dimension::tick(dimension) is wrapped; on the
// client tick thread only (the singleplayer server ticks its own dimensions elsewhere, and a thunder
// level there would spawn real lightning) the dimension's Weather (+0x1E8) gets its levels overwritten:
// rain old/now +0x34/+0x38, thunder old/now +0x40/+0x44.
// Snow is the game's own: LevelRendererCamera::doRainUpdate asks the biomes around for their temperature and draws snow up to 0.15,
// without splashes and rain sound; inside it every biome answers "cold". Flakes end at the biome's snow line, far up in warm ones: they
// get the height where rain ends instead. What falls besides (petals, leaves) are the game's own particles, dropped around the camera
// under the open sky.
#include "common.h"
#include "sigs.h"
#include "weather.h"
#include "world.h"
#include "offsets.h"
#include <algorithm>
#include <array>
#include <random>

namespace
{
    using namespace ModuleUtil;

    std::atomic<float> s_rain = -1.f, s_lightning = -1.f; // < 0 = no override

    using DimensionTickFn = void(__fastcall*)(void* dimension);
    DimensionTickFn oDimensionTick;
    void __fastcall hkDimensionTick(void* dimension)
    {
        oDimensionTick(dimension);
        const bool clear = Weather::forceClear;
        const float rain = clear ? 0.f : s_rain.load(), lightning = clear ? 0.f : s_lightning.load();
        if (rain < 0.f || GetCurrentThreadId() != Game::ClientTickThread()) return;
        uintptr_t weather = 0;
        if (!Game::Read(reinterpret_cast<uintptr_t>(dimension) + 0x1E8, weather) || !weather) return;
        Game::Write(weather + 0x34, rain);
        Game::Write(weather + 0x38, rain);
        Game::Write(weather + 0x40, lightning);
        Game::Write(weather + 0x44, lightning);
    }

    std::atomic<bool> s_snow = false;
    std::atomic<int> s_falling = 0;       // setting "Falling", index into kFalling
    std::atomic<float> s_perSecond = 0.f; // particles
    std::atomic<float> s_radius = 18.f;   // blocks around the camera in which they fall
#ifdef CLAWZ_DEV
    std::atomic<int> s_debugParticle = 0;
#endif
    const std::vector<int> kFalling[] = {{}, {Off::ParticleType::kCherryLeaves},
                                         {Off::ParticleType::kOrangeLeaves, Off::ParticleType::kRedLeaves, Off::ParticleType::kYellowLeaves},
                                         {Off::ParticleType::kPaleOakLeaves}};

    using TemperatureFn = float(__fastcall*)(void* biome, void* region, const int* pos);
    TemperatureFn oTemperature;
    thread_local bool t_cold = false; // inside doRainUpdate, with Snow chosen
    float __fastcall hkTemperature(void* biome, void* region, const int* pos) { return t_cold ? 0.f : oTemperature(biome, region, pos); }

    struct Block { int x, y, z; };
    using TopRainFn = Block*(__fastcall*)(void* chunk, Block* out, const void* pos);
    TopRainFn oTopRain;
    thread_local Block t_top{}; // the last answer inside doRainUpdate: asked for each column right before the snow
    Block* __fastcall hkTopRain(void* chunk, Block* out, const void* pos)
    {
        Block* r = oTopRain(chunk, out, pos);
        if (t_cold && r) t_top = *r;
        return r;
    }
    using TopSnowFn = Block*(__fastcall*)(Block* out, void* region, const Block* pos);
    TopSnowFn oTopSnow;
    Block* __fastcall hkTopSnow(Block* out, void* region, const Block* pos)
    {
        Block* r = oTopSnow(out, region, pos);
        if (t_cold && r && t_top.x == r->x && t_top.z == r->z) r->y = t_top.y;
        return r;
    }

    using CanSeeSkyFn = bool(__fastcall*)(uintptr_t region, const int* pos);
    CanSeeSkyFn s_canSeeSky;
    thread_local bool t_dropping = false;

    // The game moves every petal anew in every frame, at 600 FPS 600 times a second. Its emitters can do that every n-th frame only and
    // draw the steps in between smoothly: about 60 steps a second look the same.
    constexpr float kStepsPerSecond = 60.f;
    std::atomic<int> s_interval = 1; // frames
    int StepInterval(float fps, int now) // changes only when the FPS clearly did
    {
        const float wanted = fps / kStepsPerSecond;
        return std::abs(wanted - now) < 0.75f ? now : std::clamp(int(std::lround(wanted)), 1, 16);
    }

    using EmitFn = void(__fastcall*)(void* emitter, const void* at, const void* speed, float a);
    EmitFn oEmit;
    void __fastcall hkEmit(void* emitter, const void* at, const void* speed, float a) // with each petal, so also back to 1 when it is off
    {
        thread_local std::array<void*, 8> t_ours{}; // emitters whose interval was raised
        thread_local size_t t_next = 0;
        const bool known = std::find(t_ours.begin(), t_ours.end(), emitter) != t_ours.end();
        if (t_dropping || known)
        {
            const uintptr_t field = reinterpret_cast<uintptr_t>(emitter) + Off::kEmitterInterval;
            const int wanted = s_falling ? s_interval.load() : 1;
            int now = 0;
            if (Game::Read(field, now) && now >= 1 && now <= 16 && now != wanted) Game::Write(field, wanted);
            if (!known) t_ours[t_next++ % t_ours.size()] = emitter;
        }
        oEmit(emitter, at, speed, a);
    }

    // Things fall in a cylinder around the camera. It is always as full as if they had been falling for a while: whatever part of it is
    // new (switched on, walked, flown, teleported) gets its share at once, the rest is replaced one by one.
    constexpr float kBelow = 3.f, kAbove = 11.f; // blocks from the camera
    constexpr float kLife = 6.f;                 // seconds in the air on average, from that height over flat ground (0.3 blocks/s^2)
    constexpr float kFill = 0.7f;                // new ones all start at rest and so stay longer than ones already falling
    constexpr float kMost = 1700.f;              // in the air per kind; the game's emitters stop at 2000

    void Drop(uintptr_t renderer) // client tick thread
    {
        static double last = 0.0;
        static float owed = 0.f, speed = 0.f, lastRadius = 0.f;
        static const std::vector<int>* lastList = nullptr; // nullptr = nothing is falling yet
        static World::Vec3 lastEye{};
        const double now = Seconds();
        const float dt = float(std::clamp(now - last, 0.001, 0.1));
        last = now;
        const std::vector<int>* list = &kFalling[std::clamp<int>(s_falling, 0, int(std::size(kFalling)) - 1)];
#ifdef CLAWZ_DEV
        static std::vector<int> debug(1);
        debug[0] = s_debugParticle;
        if (debug[0]) list = &debug;
#endif
        uintptr_t region = 0, level = 0;
        if (list->empty() || !s_canSeeSky || !World::Ready() || !Game::Read(renderer + Off::kRendererRegion, region) || !region ||
            !Game::Read(renderer + Off::kRendererLevel, level) || level != World::Level()) // not while the world changes
        {
            lastList = nullptr;
            return;
        }
        static std::minstd_rand random{std::random_device{}()};
        const auto between = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(random); };
        const World::Vec3 eye = World::ViewPos();
        const float radius = s_radius;
        const bool fresh = list != lastList;
        const float moved = std::hypot(eye.x - lastEye.x, eye.z - lastEye.z);
        if (fresh) owed = speed = 0.f;
        else if (moved < radius) speed += (moved / dt - speed) * (std::min)(1.f, dt * 4.f); // a teleport isn't speed

        // Those left behind stay in the air for a while: the faster, the thinner, so that there is room for new ones ahead.
        const float inside = s_perSecond * kLife, behind = 2.f * speed * (kLife * 0.5f) / (kPi * radius);
        const float share = (std::min)(1.f, kMost * list->size() / (std::max)(1.f, inside * (1.f + behind)));
        const auto drop = [&](bool onlyNew) {
            const float angle = between(0.f, 2.f * kPi), distance = radius * std::sqrt(between(0.f, 1.f));
            const World::Vec3 at{eye.x + std::cos(angle) * distance, eye.y + between(-kBelow, kAbove), eye.z + std::sin(angle) * distance};
            if (onlyNew && std::hypot(at.x - lastEye.x, at.z - lastEye.z) < lastRadius && at.y > lastEye.y - kBelow && at.y < lastEye.y + kAbove) return;
            const int block[3] = {int(std::floor(at.x)), int(std::floor(at.y)), int(std::floor(at.z))};
            if (!s_canSeeSky(region, block)) return;
            t_dropping = true;
            World::SpawnParticle(level, (*list)[random() % list->size()], at);
            t_dropping = false;
        };
        if (fresh || moved > 0.f || eye.y != lastEye.y || radius > lastRadius)
            for (int n = int(inside * share * kFill + between(0.f, 1.f)); n > 0; --n) drop(!fresh);
        for (owed += dt * s_perSecond * share; owed >= 1.f; owed -= 1.f) drop(false);
        lastEye = eye, lastRadius = radius, lastList = list;
#ifdef CLAWZ_DEV
        if (const double ms = (Seconds() - now) * 1000.0; ms > 1.0) Log("falling: %.2f ms in one tick%s", ms, fresh ? ", all new" : "");
#endif
    }

    using RainUpdateFn = void*(__fastcall*)(void* renderer, void* result);
    RainUpdateFn oRainUpdate;
    void* __fastcall hkRainUpdate(void* renderer, void* result)
    {
        static bool last = false;
        t_cold = s_snow && !Weather::forceClear;
        uintptr_t weather = 0;
        if (t_cold != last && Game::Read(reinterpret_cast<uintptr_t>(renderer) + Off::kRendererWeather, weather) && weather)
        {
            last = t_cold;
            Game::Write(weather + Off::kWeatherMapDirty, uint8_t(1));
        }
        void* r = oRainUpdate(renderer, result);
        t_cold = false;
        Drop(reinterpret_cast<uintptr_t>(renderer));
        return r;
    }

    class WeatherChanger : public Module
    {
    public:
        enum { kWeather, kStrength, kDarkness, kSpeed, kFall, kAmount, kDistance };
        enum { kClear, kRain, kStorm, kSnow, kUnchanged };
        WeatherChanger() : Module("Weather Changer", "Clear sky, rain, snow or falling petals, only for you", Category::World)
        {
            settings.push_back(Setting::MakeChoice("Weather", 1, {"Clear", "Rain", "Thunderstorm", "Snow", "Unchanged"})
                                   .Descs({"No rain or snow, even when the server says otherwise", "Rain, or snow in cold biomes",
                                           "Heavy rain under a dark sky (lightning strikes come from the server)",
                                           "Snowfall everywhere it could rain (not in deserts)", "The world's own weather"}));
            settings.push_back(Setting::MakeSlider("Rain strength", 100.f, 10.f, 100.f, "%.0f%%"));
            settings.push_back(Setting::MakeSlider("Storm darkness", 100.f, 10.f, 100.f, "%.0f%%").Under(kWeather, 2));
            settings.push_back(Setting::MakeSlider("Transition", 3.f, 0.f, 10.f, "%.0f s").Desc("How long the weather takes to change"));
            settings.push_back(Setting::MakeChoice("Falling", 0, {"Nothing", "Cherry petals", "Autumn leaves", "Pale oak leaves"}).Desc("The game's own particles, under the open sky, in any weather"));
            settings.push_back(Setting::MakeSlider("Amount", 40.f, 5.f, 100.f, "%.0f%%"));
            settings.push_back(Setting::MakeSlider("Distance", 18.f, 6.f, 40.f, "%.0f blocks").Desc("How far around you they fall: closer is denser, with the same number of them"));
        }
        bool SettingVisible(int index) const override
        {
            const int w = settings[kWeather].choice;
            if (index == kStrength) return w != kClear && w != kUnchanged;
            if (index == kSpeed) return w != kUnchanged;
            return (index != kAmount && index != kDistance) || settings[kFall].choice != 0;
        }

        void OnEnable() override { rain = lightning = 0.f; }
        void OnFrame() override
        {
            const int w = settings[kWeather].choice;
            s_falling = settings[kFall].choice;
            s_perSecond = settings[kAmount].value * 2.f;
            s_radius = settings[kDistance].value;
            s_snow = w == kSnow;
            s_interval = StepInterval(State::fps, s_interval);
            if (w == kUnchanged)
            {
                rain = lightning = 0.f;
                s_rain = s_lightning = -1.f;
                return;
            }
            const float targetRain = w == 0 ? 0.f : settings[kStrength].value / 100.f;
            const float targetLightning = w == 2 ? settings[kDarkness].value / 100.f : 0.f;
            const float time = settings[kSpeed].value, speed = time > 0.f ? 1.f / time : 1000.f;
            rain = Approach(rain, targetRain, speed);
            lightning = Approach(lightning, targetLightning, speed);
            s_lightning = lightning;
            s_rain = rain;
        }
        void OnDisable() override
        {
            s_rain = s_lightning = -1.f;
            s_snow = false, s_falling = 0;
        }

    private:
        float rain = 0.f, lightning = 0.f;
    };
}

Module* CreateWeatherChanger()
{
    auto* m = new WeatherChanger();
    m->available = Hook(Sigs::Resolve(Sigs::DimensionTick), &hkDimensionTick, reinterpret_cast<void**>(&oDimensionTick), "Dimension::tick");
    s_canSeeSky = reinterpret_cast<CanSeeSkyFn>(Sigs::Resolve(Sigs::CanSeeSky));
    Hook(Sigs::Resolve(Sigs::BiomeTemperature), &hkTemperature, reinterpret_cast<void**>(&oTemperature), "Biome::getTemperature");
    Hook(Sigs::Resolve(Sigs::TopRain), &hkTopRain, reinterpret_cast<void**>(&oTopRain), "LevelChunk::getTopRainBlockPos");
    Hook(Sigs::Resolve(Sigs::TopSnow), &hkTopSnow, reinterpret_cast<void**>(&oTopSnow), "WeatherHelpers::getTopSnowBlockPos");
    Hook(Sigs::Resolve(Sigs::EmitParticle), &hkEmit, reinterpret_cast<void**>(&oEmit), "ParticleEmitterActual::emitParticleManually");
    Hook(Sigs::Resolve(Sigs::RainUpdate), &hkRainUpdate, reinterpret_cast<void**>(&oRainUpdate), "LevelRendererCamera::doRainUpdate");
    return m;
}

#ifdef CLAWZ_DEV
void WeatherDebugParticle(int type) // with the module off: it sets its own amount
{
    s_debugParticle = type;
    s_perSecond = 80.f;
}
#else
void WeatherDebugParticle(int) {}
#endif
