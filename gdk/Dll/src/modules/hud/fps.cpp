// FPS Counter: frames per second, with the average, the 1% low and the frame time next to it. All of it comes from
// the time between the frames our Present hook sees.
#include "hudstyle.h"

namespace
{
    using namespace ModuleUtil;

    class FpsCounter : public StyledHud
    {
    public:
        enum { kLabelText, kAverage, kLow, kFrameTime, kWindow, kRate, kColorBy, kGood, kOk };
        FpsCounter() : StyledHud("FPS Counter", "Frames per second", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeChoice("Label text", 0, {"FPS", "fps", "Frames"}));
            settings.push_back(Setting::MakeToggle("Show average", false));
            settings.push_back(Setting::MakeToggle("Show 1% low", false).Desc("How low the worst frames drop: the lower, the more it stutters"));
            settings.push_back(Setting::MakeToggle("Show frame time", false));
            settings.push_back(Setting::MakeSlider("Measure over", 10.f, 2.f, 30.f, "%.0f s").In("TIMING", "Average / low"));
            settings.push_back(Setting::MakeSlider("Update every", 0.5f, 0.1f, 2.f, "%.1f s").In("TIMING", "Update every"));
            settings.push_back(Setting::MakeToggle("Color by FPS", false).In("COLORS"));
            settings.push_back(Setting::MakeSlider("Good from", 60.f, 30.f, 240.f, "%.0f").Under(kColorBy).In("COLORS", "Good from"));
            settings.push_back(Setting::MakeSlider("Okay from", 30.f, 10.f, 144.f, "%.0f").Under(kColorBy).In("COLORS", "Okay from"));
            rating.Add(this, kColorBy);
            AddStyle();
        }
        bool SettingVisible(int i) const override { return i != kWindow || settings[kAverage].on || settings[kLow].on; }

        void OnFrame() override { Measure(); }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            if (!enabled && preview) m_fps = m_average = State::fps, m_low = m_fps * 0.7f; // the inspector of a switched-off counter
            char fps[16], average[16], low[16], time[16];
            snprintf(fps, sizeof fps, "%.0f", m_fps);
            snprintf(average, sizeof average, "%.0f", m_average);
            snprintf(low, sizeof low, "%.0f", m_low);
            snprintf(time, sizeof time, "%.1f ms", m_fps > 0.f ? 1000.f / m_fps : 0.f);
            static const char* kLabels[] = {"FPS", "fps", "Frames"};
            HudPart parts[4];
            int n = 0;
            parts[n++] = {kLabels[std::clamp(S(kLabelText).choice, 0, 2)], fps, Rate(m_fps)};
            if (S(kAverage).on) parts[n++] = {"AVG", average, Rate(m_average)};
            if (S(kLow).on) parts[n++] = {"1% LOW", low, Rate(m_low)};
            if (S(kFrameTime).on) parts[n++] = {"", time};
            return Parts(dl, pos, parts, n);
        }

    private:
        RatingLook rating;
        std::vector<float> m_times; // ring of frame times, seconds
        size_t m_next = 0;
        float m_fps = 0.f, m_average = 0.f, m_low = 0.f;
        double m_since = 0.0;
        int m_frames = 0;

        ImU32 Rate(float fps) const
        {
            if (!settings[kColorBy].on) return 0;
            return rating.Color(fps >= settings[kGood].value ? 0 : fps >= settings[kOk].value ? 1 : 2);
        }

        void Measure()
        {
            constexpr size_t kRing = 16384;
            if (m_times.empty()) m_times.resize(kRing, 0.f);
            m_times[m_next] = ImGui::GetIO().DeltaTime;
            m_next = (m_next + 1) % kRing;
            ++m_frames;
            const double now = Seconds();
            if (m_since == 0.0) m_since = now, m_frames = 0;
            const double elapsed = now - m_since;
            if (elapsed < settings[kRate].value && m_fps > 0.f) return;
            if (elapsed < 0.05) return;
            m_fps = static_cast<float>(m_frames / elapsed);
            m_since = now, m_frames = 0;
            if (!settings[kAverage].on && !settings[kLow].on) return;
            // The last seconds, newest first.
            static std::vector<float> sample;
            sample.clear();
            double sum = 0.0;
            for (size_t i = 1; i <= kRing && sum < settings[kWindow].value; ++i)
            {
                const float t = m_times[(m_next + kRing - i) % kRing];
                if (t <= 0.f) break;
                sample.push_back(t), sum += t;
            }
            if (sample.empty()) return;
            m_average = static_cast<float>(sample.size() / sum);
            // 1% low: the average over the slowest hundredth of the frames.
            const size_t worst = std::max<size_t>(sample.size() / 100, 1);
            std::nth_element(sample.begin(), sample.begin() + (worst - 1), sample.end(), std::greater<float>());
            double slow = 0.0;
            for (size_t i = 0; i < worst; ++i) slow += sample[i];
            m_low = static_cast<float>(worst / slow);
        }
    };
}

Module* CreateFpsCounter() { return new FpsCounter(); }
