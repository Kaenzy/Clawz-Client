// Fog: depth-based distance fog drawn by gfx/post.* (smooth fade, fogged sky, unfogged hand) in the
// game's fog color or a custom one. FogControl (below) owns the game's fog constants for every module.
#include "common.h"
#include "fogcontrol.h"
#include "post.h"

namespace
{
    using namespace ModuleUtil;

    // A shader constant whose data pointer can be pointed at our scratch copy.
    struct Redirect
    {
        uintptr_t constant = 0;
        int count = 0;
        float* slot = nullptr; // the real uploaded slot (while redirected)
        bool redirected = false;
        float scratch[4] = {}; // the game's wish while redirected

        void Find(const char* name, int expected)
        {
            constant = Game::FindShaderConstant("PerFrameConstants", name);
            uint8_t n = 0;
            if (!constant || !Game::Read(constant + 0x30, n) || n != expected) constant = 0;
            count = expected;
        }
        float* Data() const
        {
            float* p = nullptr;
            return constant && Game::Read(constant + 0x40, p) ? p : nullptr;
        }
        // What the game wants this frame.
        bool Wish(float* out) const
        {
            if (redirected) return memcpy(out, scratch, count * sizeof(float)), true;
            const float* p = Data();
            return p && Game::Read(p, out, count * sizeof(float));
        }
        void Set(bool on)
        {
            if (!constant || on == redirected) return;
            float** data = reinterpret_cast<float**>(constant + 0x40);
            if (on)
            {
                slot = *data;
                memcpy(scratch, slot, count * sizeof(float));
                *data = scratch;
            }
            else
            {
                *data = slot;
                memcpy(slot, scratch, count * sizeof(float));
            }
            redirected = on;
        }
    };
    // Static storage: the game may still write the scratch copies right after unload starts.
    Redirect s_control, s_color;
    bool s_found = false;

    // This frame's wishes.
    int s_noFog = 0;
    bool s_customColor = false, s_sky = false;
    ImVec4 s_customRgb, s_skyRgb;

    void FindConstants()
    {
        // Until both are found (the registry only exists once the game set up rendering), look again once a second.
        static ULONGLONG s_next = 0;
        if (s_found || GetTickCount64() < s_next) return;
        s_next = GetTickCount64() + 1000;
        if (!s_control.constant) s_control.Find("FOG_CONTROL", 2);
        if (!s_color.constant) s_color.Find("FOG_COLOR", 4);
        s_found = s_control.constant && s_color.constant;
    }

    class Fog : public Module
    {
    public:
        enum { kDistance, kSoftness, kOpacity, kSky, kColor, kCustom, kNight, kKeepWater };
        Fog() : Module("Fog", "Thick or thin fog that fades smoothly with distance, in any color", Category::Render)
        {
            settings.push_back(Setting::MakeSlider("Distance", 40.f, 6.f, 256.f, "%.0f blocks").In("FOG", "Distance"));
            settings.push_back(Setting::MakeSlider("Softness", 60.f, 0.f, 100.f, "%.0f%%").In("FOG", "Softness"));
            settings.push_back(Setting::MakeSlider("Opacity", 100.f, 10.f, 100.f, "%.0f%%").In("FOG", "Opacity"));
            settings.push_back(Setting::MakeSlider("Sky fog", 100.f, 0.f, 100.f, "%.0f%%").In("FOG", "Sky"));
            settings.push_back(Setting::MakeChoice("Color", 0, {"Vanilla", "Custom", "Rainbow"}));
            settings.push_back(Setting::MakeColor("Fog color", IM_COL32(178, 196, 222, 255)).Under(kColor, 1));
            settings.push_back(Setting::MakeToggle("Darker at night", true));
            settings.push_back(Setting::MakeToggle("Keep water and lava fog", true));
            FindConstants();
            available = s_control.constant && s_color.constant;
        }

        bool Recheck() override // the shader constants registry exists only once the game set up rendering
        {
            FindConstants();
            return s_control.constant && s_color.constant;
        }

        void OnFrame() override
        {
            if (settings[kKeepWater].on && FogControl::GameUnderwater()) return; // the game's own close fog
            float game[4] = {0.7f, 0.8f, 0.9f, 1.f};
            FogControl::GameColor(game);
            const int mode = settings[kColor].choice;
            ImVec4 c = mode == 0 ? ImVec4(game[0], game[1], game[2], 1.f)
                                 : ImGui::ColorConvertU32ToFloat4(mode == 2 ? World::Rainbow(Now() * 0.05f) : settings[kCustom].color);
            if (mode != 0 && settings[kNight].on)
            {
                // Follow the game's day/night brightness (its fog color is dark at night).
                const float l = game[0] * 0.2126f + game[1] * 0.7152f + game[2] * 0.0722f;
                const float k = std::clamp(l / 0.75f, 0.12f, 1.f);
                c.x *= k, c.y *= k, c.z *= k;
            }
            if (mode != 0) FogControl::CustomColor(c); // the game's own fog at the chunk edge matches
            Post::Fog f;
            f.distance = settings[kDistance].value;
            f.softness = settings[kSoftness].value / 100.f;
            f.opacity = settings[kOpacity].value / 100.f;
            f.sky = settings[kSky].value / 100.f;
            f.color[0] = c.x, f.color[1] = c.y, f.color[2] = c.z;
            float yaw = 0.f, pitch = 0.f;
            if (Game::PlayerRotation(yaw, pitch)) f.pitch = pitch;
            Post::SetFog(f);
        }
    };
}

namespace FogControl
{
    void NoFog(int mode) { s_noFog = mode; }
    void CustomColor(ImVec4 rgb) { s_customColor = true, s_customRgb = rgb; }
    void SkyColor(ImVec4 rgb) { s_sky = true, s_skyRgb = rgb; }

    bool GameUnderwater()
    {
        float c[2] = {0.6f, 1.f};
        return s_control.Wish(c) && c[1] < 0.3f;
    }

    bool GameColor(float* rgba) { return s_color.Wish(rgba); }

    void Apply()
    {
        FindConstants();

        // Distance (No Render)
        s_control.Set(s_control.constant && s_noFog);
        if (s_control.redirected)
        {
            float start = s_control.scratch[0], end = s_control.scratch[1];
            if (s_noFog == 1) start = 900.f, end = 1000.f; // far beyond any render distance (start < end keeps the ratio finite)
            else start = start + (end - start) * 0.75f, end = end * 1.6f;
            s_control.slot[0] = start, s_control.slot[1] = end;
        }

        // Color (Fog module, else Skybox)
        s_color.Set(s_color.constant && (s_customColor || s_sky));
        if (s_color.redirected)
        {
            const ImVec4 c = s_customColor ? s_customRgb : s_skyRgb;
            s_color.slot[0] = c.x, s_color.slot[1] = c.y, s_color.slot[2] = c.z, s_color.slot[3] = s_color.scratch[3];
        }

        s_noFog = 0, s_customColor = false, s_sky = false; // wishes last one frame
    }

    void Release()
    {
        s_control.Set(false);
        s_color.Set(false);
    }
}

Module* CreateFog() { return new Fog(); }
