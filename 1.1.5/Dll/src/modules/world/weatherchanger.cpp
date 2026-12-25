// Weather Changer: client-side rain / thunderstorm levels through No Render's Weather::tick hook
// (render/norender.cpp, WeatherHooks): rain level +0x2C/+0x30 and lightning level +0x38/+0x3C are
// overwritten after every client tick. Rain turns to snow in cold biomes by itself; Snow also moves the
// weather renderer's rain amount into snow (WeatherHooks::SetSnow, norender.cpp) so it snows everywhere.
// Lightning bolts come from the server, so a thunderstorm only darkens the sky.
#include "common.h"

namespace WeatherHooks
{
    void Set(float rain, float lightning); // < 0 = no override
    void SetSnow(bool snow);
    bool Available();
    bool SnowAvailable();
}

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Weather Changer
    class WeatherChanger : public Module
    {
    public:
        // Choice indices are saved in configs: Snow is appended after Thunderstorm.
        enum { kWeather, kStrength, kDarkness, kSpeed };
        enum { kClear, kRain, kThunder, kSnow };
        WeatherChanger() : Module("Weather Changer", "Clear sky, rain, a storm or snow, only for you", Category::World)
        {
            settings.push_back(Setting::MakeChoice("Weather", 1, {"Clear", "Rain", "Thunderstorm", "Snow"})
                                   .Descs({"No rain or snow, even when the server says otherwise", "Rain, or snow in cold biomes",
                                           "Heavy rain under a dark sky (lightning strikes come from the server)",
                                           "Snowfall everywhere, also in warm biomes"}));
            settings.push_back(Setting::MakeSlider("Rain strength", 100.f, 10.f, 100.f, "%.0f%%").Label("Strength"));
            settings.push_back(Setting::MakeSlider("Storm darkness", 100.f, 10.f, 100.f, "%.0f%%").Under(kWeather, 2));
            settings.push_back(Setting::MakeSlider("Transition", 3.f, 0.f, 10.f, "%.0f s").Desc("How long the weather takes to change"));
        }
        bool SettingVisible(int index) const override { return index != kStrength || settings[kWeather].choice != kClear; }

        void OnEnable() override { rain = lightning = 0.f; }
        void OnFrame() override
        {
            const int w = settings[kWeather].choice;
            const float targetRain = w == kClear ? 0.f : settings[kStrength].value / 100.f;
            const float targetLightning = w == kThunder ? settings[kDarkness].value / 100.f : 0.f;
            const float time = settings[kSpeed].value, speed = time > 0.f ? 1.f / time : 1000.f;
            rain = Approach(rain, targetRain, speed);
            lightning = Approach(lightning, targetLightning, speed);
            WeatherHooks::Set(rain, lightning);
            WeatherHooks::SetSnow(w == kSnow);
        }
        void OnDisable() override
        {
            WeatherHooks::Set(-1.f, -1.f);
            WeatherHooks::SetSnow(false);
        }

    private:
        float rain = 0.f, lightning = 0.f;
    };
}

Module* CreateWeatherChanger()
{
    auto* m = new WeatherChanger();
    m->available = WeatherHooks::Available(); // CreateNoRender (before it) hooked Weather::tick
    return m;
}
