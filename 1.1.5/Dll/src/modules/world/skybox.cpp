// Skybox: replaces the overworld sky with an image or a procedural sky (gfx/sky.*).
// LevelRenderer::renderSky @0x1405ACE40 (lr, partial, ?) draws the sky plane, then sunMoon
// @0x1405AD330 (lr, partial, bool) twice and stars @0x1405AD1D0 (lr, partial, ?). Our hook draws the
// sky instead of the sky plane, then calls sunMoon (and stars if kept); No Render hides them via SkyHooks. Dimension = lr+0x688
// (id +0x12C: 0 overworld, 2 End), below-water flag lr+0x671. Clouds @0x1405AD6A0 (lr, partial).
// Night = Dimension::getStarBrightness @0x140B8EFE0 (0..0.5, follows Time Changer).
// Fog: FogControl sets the FOG_COLOR shader constant to the sky's horizon color in the camera's
// direction, so distant terrain fades into the image.
#include "common.h"
#include "post.h"
#include "config.h"
#include "sky.h"
#include "fogcontrol.h"
#include "packs.h"
#include <shellapi.h>

namespace
{
    using namespace ModuleUtil;

    enum
    {
        kStyle, kImage, kClouds, kCloudSpeed, kTop, kHorizon, kNebula, kNebula2, kAuroraA, kAuroraB,
        kCycle, kNight, kBrightness, kSaturation, kStars, kRotation, kSpin, kSunMoon, kVanillaStars, kMatchFog
    };
    const char* kBuiltin[] = {"builtin:SKY_CLOUDS", "builtin:SKY_SUNSET", "builtin:SKY_GOLDEN", "builtin:SKY_DUSK", "builtin:SKY_MILKYWAY"};
    constexpr int kCustom = 5;

    std::string Utf8(const std::wstring& w)
    {
        std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), static_cast<int>(s.size()), nullptr, nullptr);
        if (!s.empty() && s.back() == 0) s.pop_back();
        return s;
    }

    std::wstring Wide(const std::string& s)
    {
        std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), static_cast<int>(w.size()));
        if (!w.empty() && w.back() == 0) w.pop_back();
        return w;
    }

    // Delete a custom sky: an image file, or a six-face folder (its images, then the folder if empty).
    bool DeleteCustom(const std::string& name)
    {
        const std::wstring path = Sky::Folder() + Wide(name);
        const DWORD attr = GetFileAttributesW(path.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) return DeleteFileW(path.c_str()) != 0;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE)
        {
            do
            {
                const std::wstring f = fd.cFileName;
                const size_t dot = f.rfind(L'.');
                std::wstring ext = dot == std::wstring::npos ? L"" : f.substr(dot);
                for (wchar_t& c : ext) c = static_cast<wchar_t>(towlower(c));
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                    (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp" || ext == L".tga" || ext == L".dds"))
                    DeleteFileW((path + L"\\" + f).c_str());
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        return RemoveDirectoryW(path.c_str()) != 0;
    }

    // ---- Resource pack skies -------------------------------------------------------------------
    // Packs live in LocalState\games\com.mojang\resource_packs (and development_resource_packs), each
    // with a manifest.json (header uuid + name). The active global packs are listed, highest priority
    // first, in minecraftpe\global_resource_packs.json ("pack_id"). A pack's sky is the cubemap at
    // textures\environment\overworld_cubemap\cubemap_0..5 (same face order Sky's folder loader reads).
    struct PackSky
    {
        std::string name; // display name, formatting codes removed
        std::string path; // UTF-8 folder of the six faces (the Sky image key)
        int priority = -1; // position in the active list, -1 = installed but not active
    };

    // Installed packs (game/packs.*) that ship a sky.
    std::vector<PackSky> ScanPackSkies()
    {
        std::vector<PackSky> out;
        for (const Packs::Info& p : Packs::Installed())
        {
            const std::wstring sky = p.dir + L"textures\\environment\\overworld_cubemap";
            bool hasSky = false;
            for (const wchar_t* ext : {L".png", L".jpg", L".jpeg"})
                hasSky |= GetFileAttributesW((sky + L"\\cubemap_0" + ext).c_str()) != INVALID_FILE_ATTRIBUTES;
            if (hasSky) out.push_back({p.name, Utf8(sky), p.priority}); // already active-first
        }
        return out;
    }

    // Saved custom-sky keys: a file / folder name in the skybox folder, "pack:active" (the sky of the
    // highest-priority active pack that has one) or "pack:" + a pack's sky folder.
    constexpr const char* kPackActive = "pack:active";

    // Shared between the menu frame and the game's sky hook (both on the render thread).
    Sky::Params s_params;
    float s_cameraYaw = 0.f;    // shader convention (0 = -Z)
    double s_lastSky = -1.0;    // when our sky last replaced the vanilla one
    float s_night = 0.f;        // last night factor seen in the world

    class Skybox : public Module
    {
    public:
        Skybox() : Module("Skybox", "Replace the sky with a photo, your own image or an animated sky", Category::World)
        {
            // Config keys (names) are kept from older versions; labels are what the page shows.
            settings.push_back(Setting::MakeChoice("Style", 0, {"Picture", "Gradient", "Space", "Aurora", "Rainbow", "Blocky"})
                                   .Label("Sky")
                                   .Descs({"A panoramic photo: pick a built-in one or use your own", "A smooth fade between two colors you choose",
                                           "Animated nebulas and stars", "Northern lights over a starry sky", "Slowly shifting rainbow colors",
                                           "Minecraft-style blocky clouds drifting by"})
                                   .In("SKY"));
            settings.push_back(Setting::MakeChoice("Image", 0, {"Clouds", "Sunset", "Golden hour", "Dusk", "Milky Way", "Custom"})
                                   .Label("Picture")
                                   .Descs({"Bright daytime clouds", "Warm evening sun on the horizon", "Low golden sunlight", "The blue hour after sunset",
                                           "A clear night full of stars", "Your resource pack's sky or your own image, chosen below"})
                                   .Under(kStyle, Sky::kImage)
                                   .In("SKY"));
            settings.push_back(Setting::MakeSlider("Cloud cover", 45.f, 0.f, 100.f, "%.0f%%").Under(kStyle, Sky::kBlocky).In("SKY"));
            settings.push_back(Setting::MakeSlider("Cloud speed", 100.f, 0.f, 400.f, "%.0f%%").Under(kStyle, Sky::kBlocky).In("SKY"));
            settings.push_back(Setting::MakeColor("Sky top", IM_COL32(58, 110, 205, 255)).Label("Top color").Under(kStyle, Sky::kGradient).In("SKY"));
            settings.push_back(Setting::MakeColor("Horizon", IM_COL32(190, 215, 245, 255)).Label("Horizon color").Under(kStyle, Sky::kGradient).In("SKY"));
            settings.push_back(Setting::MakeColor("Nebula", IM_COL32(150, 70, 210, 255)).Label("Nebula color").Under(kStyle, Sky::kSpace).In("SKY"));
            settings.push_back(Setting::MakeColor("Nebula 2", IM_COL32(40, 120, 220, 255)).Label("Second nebula").Under(kStyle, Sky::kSpace).In("SKY"));
            settings.push_back(Setting::MakeColor("Aurora", IM_COL32(60, 255, 150, 255)).Label("Aurora color").Under(kStyle, Sky::kAurora).In("SKY"));
            settings.push_back(Setting::MakeColor("Aurora 2", IM_COL32(120, 80, 255, 255)).Label("Second aurora").Under(kStyle, Sky::kAurora).In("SKY"));

            settings.push_back(Setting::MakeToggle("Day and night cycle", true)
                                   .Descs({"Off: this sky stays exactly the same, day and night", "The sky changes when night falls"})
                                   .In("DAY & NIGHT"));
            settings.push_back(Setting::MakeChoice("Night sky", 1, {"Darker", "Milky Way", "Space"})
                                   .Descs({"Your sky gets darker and stars come out", "Fades into a Milky Way photo at night",
                                           "Fades into the animated Space sky at night"})
                                   .Under(kCycle)
                                   .In("DAY & NIGHT"));

            settings.push_back(Setting::MakeSlider("Brightness", 100.f, 20.f, 200.f, "%.0f%%").In("LOOK", "Brightness"));
            settings.push_back(Setting::MakeSlider("Saturation", 100.f, 0.f, 200.f, "%.0f%%").In("LOOK", "Saturation"));
            settings.push_back(Setting::MakeSlider("Stars", 60.f, 0.f, 100.f, "%.0f%%").In("LOOK", "Stars"));
            settings.push_back(Setting::MakeSlider("Rotation", 0.f, 0.f, 360.f, "%.0f°").In("MOTION", "Rotation"));
            settings.push_back(Setting::MakeSlider("Rotation speed", 0.f, 0.f, 3.f, "%.1f°/s").In("MOTION", "Spin"));

            settings.push_back(Setting::MakeToggle("Sun and moon", true)
                                   .Descs({"Hidden", "Minecraft's sun and moon move across your sky"})
                                   .In("EXTRAS"));
            settings.push_back(
                Setting::MakeToggle("Vanilla stars", false).Label("Minecraft's stars").Desc("Also draw the game's own stars at night").In("EXTRAS"));
            settings.push_back(Setting::MakeToggle("Match fog to the sky", true)
                                   .Label("Blend fog into the sky")
                                   .Desc("Far-away terrain fades into the sky's color")
                                   .In("EXTRAS"));
        }

        // Space and Aurora are night skies already: the day/night options don't apply to them.
        bool NightSky() const { return settings[kStyle].choice == Sky::kSpace || settings[kStyle].choice == Sky::kAurora; }
        bool Cycle() const { return settings[kCycle].on && !NightSky(); }
        bool SettingVisible(int i) const override
        {
            if (i == kCycle || i == kNight) return !NightSky();
            if (i == kStars) return NightSky() || settings[kStyle].choice == Sky::kRainbow || (Cycle() && settings[kNight].choice != Sky::kNightImage); // where stars are drawn
            if (i == kVanillaStars) return Cycle();
            return true;
        }

        // Params for the current settings; `night` from the world (or the preview).
        Sky::Params Build(float night) const
        {
            Sky::Params p;
            p.style = settings[kStyle].choice;
            const float t = Now();
            p.rotation = (settings[kRotation].value + settings[kSpin].value * t) * kPi / 180.f;
            p.rotation -= std::floor(p.rotation / (2 * kPi)) * 2 * kPi;
            p.time = t;
            p.brightness = settings[kBrightness].value / 100.f;
            p.saturation = settings[kSaturation].value / 100.f;
            p.night = Cycle() ? night : 0.f;
            p.nightMode = Cycle() ? settings[kNight].choice : Sky::kNightKeep;
            p.stars = settings[kStars].value / 100.f;
            p.clouds = settings[kClouds].value / 100.f;
            p.cloudSpeed = settings[kCloudSpeed].value / 100.f;
            const int colors[6] = {kTop, kHorizon, kNebula, kNebula2, kAuroraA, kAuroraB};
            for (int i = 0; i < 6; ++i) p.colors[i] = ImGui::ColorConvertU32ToFloat4(settings[colors[i]].color);
            return p;
        }

        // Installed pack skies, rescanned every few seconds (packs can change while the game runs).
        const std::vector<PackSky>& Packs() const
        {
            if (Now() - m_packsAt > 4.f) m_packs = ScanPackSkies(), m_packsAt = Now();
            return m_packs;
        }
        const PackSky* ActivePack() const
        {
            for (const PackSky& p : Packs())
                if (p.priority >= 0) return &p; // sorted: highest priority first
            return nullptr;
        }

        void RefreshCustomList()
        {
            m_list = Sky::ListCustom();
            m_listed = Now();
        }

        std::string DayKey()
        {
            const int image = settings[kImage].choice;
            if (image < kCustom) return kBuiltin[image];
            // Configs can be imported. Only resolve entries that our pickers discovered.
            if (m_custom.starts_with("pack:"))
            {
                if (m_custom == kPackActive)
                {
                    const PackSky* p = ActivePack();
                    return p ? p->path : std::string(kBuiltin[0]);
                }
                for (const PackSky& p : Packs())
                    if (m_custom.compare(5, std::string::npos, p.path) == 0) return p.path;
                return kBuiltin[0];
            }
            if (Now() - m_listed > 2.f) RefreshCustomList();
            if (!std::binary_search(m_list.begin(), m_list.end(), m_custom)) return kBuiltin[0];
            return Utf8(Sky::Folder()) + m_custom;
        }

        void UpdateImages()
        {
            const bool image = settings[kStyle].choice == Sky::kImage;
            const bool nightImage = Cycle() && settings[kNight].choice == Sky::kNightImage;
            Sky::SetImages(image ? DayKey() : "", nightImage ? kBuiltin[4] : "");
        }

        void OnFrame() override
        {
            UpdateImages();
            s_params = Build(s_night);
            FogFrame();
        }
        void OnDisable() override
        {
            Sky::SetImages("", ""); // frees the textures
        }

        void WriteExtra(std::string& out) override
        {
            if (!m_custom.empty()) out += "x:custom=" + m_custom + "\n";
        }
        void ReadExtra(const char* key, const char* value) override
        {
            if (!strcmp(key, "custom")) m_custom = value;
        }

        // "Your own" picture: the custom skies right under the Picture row.
        void AfterSetting(int index, float fullWidth) override
        {
            if (index != kImage || settings[kImage].choice != kCustom) return;
            const float indent = 12.f, width = fullWidth - indent;
            ImGui::Indent(indent);
            const bool inUse = settings[kStyle].choice == Sky::kImage;
            const std::vector<PackSky>& packs = Packs();
            if (!packs.empty())
            {
                // "Active resource pack": follows whatever pack is turned on in the game's settings.
                const PackSky* active = ActivePack();
                const bool autoSel = inUse && m_custom == kPackActive;
                std::string desc = active ? "Follows your active pack  ·  now: " + active->name : std::string("None of your active packs has a sky right now");
                if (autoSel && Sky::Loading()) desc = "Loading...";
                if (Theme::ListRow("skypackauto", "Active resource pack", desc.c_str(), autoSel ? Theme::Accent() : IM_COL32(110, 110, 130, 255),
                                   m_packHover[0], width, false) == 1)
                    Use(kPackActive);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f); // list rows sit 6 px apart
                for (size_t i = 0; i < packs.size() && i + 1 < std::size(m_packHover); ++i)
                {
                    const std::string key = "pack:" + packs[i].path;
                    const bool selected = inUse && m_custom == key;
                    const char* d = selected && Sky::Loading()                  ? "Loading..."
                                    : selected && packs[i].path == Sky::LoadError() ? "Couldn't read this sky"
                                    : selected                                     ? "In use"
                                    : packs[i].priority >= 0 ? "Resource pack (active)  ·  click to use" : "Resource pack  ·  click to use";
                    char id[24];
                    snprintf(id, sizeof id, "skypack%zu", i);
                    if (Theme::ListRow(id, packs[i].name.c_str(), d, selected ? Theme::Accent() : IM_COL32(110, 110, 130, 255), m_packHover[i + 1],
                                       width, false) == 1)
                        Use(key);
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f);
                }
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6.f);
            }
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
            ImGui::TextDisabled("Put an image into the skybox folder: a 2:1 panorama, a 4:3 cubemap cross, or a folder with six faces "
                                "(front, back, left, right, top, bottom, or a resource pack's cubemap_0..5). Then click it below.");
            ImGui::PopTextWrapPos();
            if (Now() - m_listed > 2.f) RefreshCustomList();
            const float half = std::floor((width - 8.f) * 0.5f);
            if (Theme::Button("##skyfolder", "Open folder", 0xE838 /* folder */, half)) OpenFolder();
            ImGui::SameLine(0, 8.f);
            if (Theme::Button("##skyreload", "Reload", 0xE72C /* refresh */, half))
            {
                RefreshCustomList();
                Sky::Reload();
            }
            m_hover.resize(m_list.size());
            const bool customOn = inUse;
            for (size_t i = 0; i < m_list.size(); ++i)
            {
                const std::string& name = m_list[i];
                const bool selected = customOn && name == m_custom;
                const bool folder = name.find('.') == std::string::npos;
                const std::string key = Utf8(Sky::Folder()) + name;
                const char* desc = selected && Sky::Loading() ? "Loading..."
                                   : selected && key == Sky::LoadError() ? "Couldn't read this image"
                                   : selected ? "In use"
                                   : folder ? "Cubemap folder  ·  click to use" : "Image  ·  click to use";
                char id[24];
                snprintf(id, sizeof id, "sky%zu", i);
                // Delete takes two clicks: the first turns the row into a confirmation.
                const bool confirm = m_confirm == name && Now() - m_confirmAt < 3.f;
                if (confirm) desc = "Click the bin again to delete it";
                const ImU32 dot = confirm ? IM_COL32(235, 95, 95, 255) : selected ? Theme::Accent() : IM_COL32(110, 110, 130, 255);
                const int hit = Theme::ListRow(id, name.c_str(), desc, dot, m_hover[i], width);
                if (hit == 1) Use(name);
                else if (hit == 2 && !confirm) m_confirm = name, m_confirmAt = Now();
                else if (hit == 2)
                {
                    const bool ok = DeleteCustom(name);
                    Log("skybox: delete %s %s", name.c_str(), ok ? "ok" : "FAILED");
                    Theme::Notify(ok ? "Sky deleted" : "Couldn't delete that sky", ok);
                    m_confirm.clear();
                    m_listed = -10.f;
                }
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f);
            }
            if (m_list.empty()) ImGui::TextDisabled("No images in the folder yet.");
            ImGui::Dummy({0, 4});
            ImGui::Unindent(indent);
        }

        bool HasPreview() const override { return true; }
        bool PreviewBackground() const override { return false; } // the sky covers the whole box
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            if (!Cycle()) return nullptr; // the same sky all the time
            choices = {"Day", "Night"};
            def = 0;
            return "Time";
        }
        const char* PreviewHint(int /*option*/) override
        {
            return Sky::Loading() ? "Loading..." : "Drag to look around";
        }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput& in) override
        {
            if (!enabled) UpdateImages(); // OnFrame doesn't run while disabled
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            m_previewTime += dt;
            if (in.dragX != 0.f) m_yaw += in.dragX * 0.35f, m_dragged = m_previewTime;
            if (m_previewTime - m_dragged > 2.f) m_yaw += dt * 6.f * std::min((m_previewTime - m_dragged - 2.f) * 0.5f, 1.f);
            const int w = static_cast<int>(b.x - a.x), h = static_cast<int>(b.y - a.y);
            const ImTextureID tex = Sky::Preview(Build(option == 1 && Cycle() ? 1.f : 0.f), w, h, m_yaw, 14.f);
            if (!tex)
            {
                const char* t = "Loading sky...";
                const ImVec2 ts = ImGui::CalcTextSize(t);
                dl->AddText({(a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f}, Theme::kTextDim, t);
                return;
            }
            dl->AddImageRounded(tex, a, b, {0, 0}, {1, 1}, IM_COL32_WHITE, 12.f);
        }

        void FogFrame()
        {
            // Underwater / in lava the game pulls the fog close: keep its color then.
            if (settings[kMatchFog].on && Seconds() - s_lastSky < 0.5 && !FogControl::GameUnderwater())
                FogControl::SkyColor(Sky::HorizonColor(s_params, s_cameraYaw));
        }

    private:
        void Use(const std::string& name)
        {
            m_custom = name;
            settings[kStyle].choice = Sky::kImage;
            settings[kImage].choice = kCustom;
        }

        void OpenFolder()
        {
            const std::wstring dir = Sky::Folder();
            const auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
            Log("skybox: open folder %ls -> %lld", dir.c_str(), static_cast<long long>(r));
            if (r <= 32)
            {
                ImGui::SetClipboardText(Utf8(dir).c_str());
                Theme::Notify("Skybox folder path copied", true);
            }
        }

        std::string m_custom;
        mutable std::vector<PackSky> m_packs;
        mutable float m_packsAt = -10.f;
        float m_packHover[33] = {};
        std::vector<std::string> m_list;
        std::vector<float> m_hover;
        float m_listed = -10.f;
        std::string m_confirm; // custom sky whose delete button was clicked once
        float m_confirmAt = -10.f;
        float m_yaw = 0.f, m_previewTime = 0.f, m_dragged = -10.f;
    };
    Skybox* s_sky;

    using SkyFn = void(__fastcall*)(void* lr, float partial, float b);
    using SunMoonFn = void(__fastcall*)(void* lr, float partial, bool first);
    using CloudsFn = void(__fastcall*)(void* lr, float partial);
    using StarBrightnessFn = float(__fastcall*)(void* dimension, float partial);
    SkyFn oRenderSky, fnStars;
    SunMoonFn fnSunMoon;
    CloudsFn oClouds;
    StarBrightnessFn fnStarBrightness;

    void __fastcall hkRenderSky(void* lr, float partial, float b)
    {
        const uintptr_t r = reinterpret_cast<uintptr_t>(lr);
        uintptr_t dim = 0;
        int dimId = -1;
        uint8_t underwater = 1;
        float view[16], proj[16];
        if (!s_sky || !s_sky->enabled || !Game::Read(r + 0x688, dim) || !dim || !Game::Read(dim + 0x12C, dimId) || dimId != 0 ||
            !Game::Read(r + 0x671, underwater) || underwater || !World::StackCamera(view, proj))
            return oRenderSky(lr, partial, b);

        if (fnStarBrightness) s_night = std::clamp(fnStarBrightness(reinterpret_cast<void*>(dim), partial) * 2.f, 0.f, 1.f);
        s_params.night = s_sky->Cycle() ? s_night : 0.f;
        if (!Sky::Draw(s_params, view, proj)) return oRenderSky(lr, partial, b);
        s_lastSky = Seconds();
        s_cameraYaw = std::atan2(-view[2], view[10]); // forward = -(row 2): atan2(f.x, -f.z)

        if (s_sky->S(kSunMoon).on && fnSunMoon) fnSunMoon(lr, partial, true), fnSunMoon(lr, partial, false); // No Render can hide them
        if (s_sky->Cycle() && s_sky->S(kVanillaStars).on && fnStars) fnStars(lr, partial, b);
    }

    // No Render's sky options (SkyHooks::Hide), also respected when Skybox calls these itself.
    std::atomic<bool> s_hideSunMoon = false, s_hideStars = false, s_hideClouds = false;
    SunMoonFn oSunMoon;
    SkyFn oStars;
    void __fastcall hkSunMoon(void* lr, float partial, bool first)
    {
        if (!s_hideSunMoon) oSunMoon(lr, partial, first);
    }
    void __fastcall hkStars(void* lr, float partial, float b)
    {
        if (!s_hideStars) oStars(lr, partial, b);
    }

    void __fastcall hkClouds(void* lr, float partial)
    {
        // A running shader pack draws its own clouds (Iris replaces the vanilla ones too).
        const bool packClouds = Post::PackOn() && PackRuntime::Drawing();
        if (!s_hideClouds && !packClouds) oClouds(lr, partial);
    }
}

namespace SkyHooks
{
    void Hide(bool sunMoon, bool stars, bool clouds)
    {
        s_hideSunMoon = sunMoon, s_hideStars = stars, s_hideClouds = clouds;
    }
}

Module* CreateSkybox()
{
    s_sky = new Skybox();
    uint8_t* sky = Modules::FindPattern("48 8B C4 57 48 81 EC 90 00 00 00 48 C7 40 A8 FE FF FF FF 48 89 58 10 48 89 70 20 0F 29 70 E8 0F 29 78 D8 48 8B 05 ?? ?? ?? ?? 48 33 C4");
    fnSunMoon = reinterpret_cast<SunMoonFn>(Modules::FindPattern(
        "48 8B C4 41 56 48 81 EC B0 00 00 00 48 C7 44 24 30 FE FF FF FF 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 0F 29 70 E8 0F 29 78 D8 44 0F 29"));
    fnStars = reinterpret_cast<SkyFn>(Modules::FindPattern(
        "48 8B C4 57 48 83 EC 70 48 C7 40 B8 FE FF FF FF 48 89 58 08 0F 29 70 E8 44 0F 29 40 D8 0F 28 F2 48 8B F9 48 8B 89 88 06 00 00 E8"));
    fnStarBrightness = reinterpret_cast<StarBrightnessFn>(Modules::FindPattern(
        "40 53 48 83 EC 30 48 8B 41 38 0F 28 D1 4C 8B 01 48 8B D9 0F 29 74 24 20 0F 28 F1 8B 90 94 01 00 00 41 FF 90 78 01 00 00"));
    uint8_t* clouds = Modules::FindPattern(
        "48 8B C4 57 48 81 EC C0 00 00 00 48 C7 40 80 FE FF FF FF 48 89 68 18 48 89 70 20 0F 29 70 E8 0F 29 78 D8 44 0F 29 40 C8 44 0F 29 48 B8 48 8B 05");
    Log("skybox: sunMoon %p stars %p starBrightness %p", fnSunMoon, fnStars, fnStarBrightness);
    s_sky->available = Hook(sky, &hkRenderSky, reinterpret_cast<void**>(&oRenderSky), "LevelRenderer::renderSky");
    Hook(clouds, &hkClouds, reinterpret_cast<void**>(&oClouds), "LevelRenderer::renderClouds");
    // Skybox keeps calling the hooked entry points (fnSunMoon / fnStars), so No Render's hiding applies there too.
    Hook(reinterpret_cast<void*>(fnSunMoon), &hkSunMoon, reinterpret_cast<void**>(&oSunMoon), "LevelRenderer::renderSunMoon");
    Hook(reinterpret_cast<void*>(fnStars), &hkStars, reinterpret_cast<void**>(&oStars), "LevelRenderer::renderStars");
    return s_sky;
}
