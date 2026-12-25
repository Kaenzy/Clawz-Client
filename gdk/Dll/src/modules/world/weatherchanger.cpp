// Weather Changer: client-side rain / thunderstorm levels. Dimension::tick(dimension) is wrapped; on the
// client tick thread only (the singleplayer server ticks its own dimensions elsewhere, and a thunder
// level there would spawn real lightning) the dimension's Weather (+0x1E8) gets its levels overwritten:
// rain old/now +0x34/+0x38, thunder old/now +0x40/+0x44.
#include "common.h"
#include "sigs.h"
#include "weather.h"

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

    class WeatherChanger : public Module
    {
    public:
        enum { kWeather, kStrength, kDarkness, kSpeed };
        WeatherChanger() : Module("Weather Changer", "Clear sky, rain or a storm, only for you", Category::World)
        {
            settings.push_back(Setting::MakeChoice("Weather", 1, {"Clear", "Rain", "Thunderstorm"})
                                   .Descs({"No rain or snow, even when the server says otherwise", "Rain, or snow in cold biomes",
                                           "Heavy rain under a dark sky (lightning strikes come from the server)"}));
            settings.push_back(Setting::MakeSlider("Rain strength", 100.f, 10.f, 100.f, "%.0f%%"));
            settings.push_back(Setting::MakeSlider("Storm darkness", 100.f, 10.f, 100.f, "%.0f%%").Under(kWeather, 2));
            settings.push_back(Setting::MakeSlider("Transition", 3.f, 0.f, 10.f, "%.0f s").Desc("How long the weather takes to change"));
        }
        bool SettingVisible(int index) const override { return index != kStrength || settings[kWeather].choice != 0; }

        void OnEnable() override { rain = lightning = 0.f; }
        void OnFrame() override
        {
            const int w = settings[kWeather].choice;
            const float targetRain = w == 0 ? 0.f : settings[kStrength].value / 100.f;
            const float targetLightning = w == 2 ? settings[kDarkness].value / 100.f : 0.f;
            const float time = settings[kSpeed].value, speed = time > 0.f ? 1.f / time : 1000.f;
            rain = Approach(rain, targetRain, speed);
            lightning = Approach(lightning, targetLightning, speed);
            s_lightning = lightning;
            s_rain = rain;
        }
        void OnDisable() override { s_rain = s_lightning = -1.f; }

    private:
        float rain = 0.f, lightning = 0.f;
    };
}

Module* CreateWeatherChanger()
{
    auto* m = new WeatherChanger();
    m->available = Hook(Sigs::Resolve(Sigs::DimensionTick), &hkDimensionTick, reinterpret_cast<void**>(&oDimensionTick), "Dimension::tick");
    return m;
}
