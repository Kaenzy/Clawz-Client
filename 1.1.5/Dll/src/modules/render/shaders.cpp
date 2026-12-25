// Shaders: either Clawz's own look (color grading, bloom, vignette, grain, sharpening; gfx/post.*) or a Java
// shader pack (Iris/OptiFine format, shaderpack/*) run on the finished world image, both before the HUD.
//
// Shader packs: LocalState\shaderpacks\ (.zip or folder). Complementary Unbound is offered for download from
// its official Modrinth CDN: the tested version only, accepted when its SHA-512 matches (the pack's code
// is never modified; the loader only applies the user's option choices, like Iris). Stage 1 runs the deferred/composite/final passes on the game's image; there is no
// shadow pass yet, so the pack's shadow option is held at "off".
#include "common.h"
#include "post.h"
#include "http.h"
#include "config.h"
#include "packs.h"
#include "fogcontrol.h"
#include "chunkcapture.h"
#include <bcrypt.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <memory>
#include <set>
#include <sstream>
#include "packconfig.h"
#include "packsource.h"
#include "gpuinfo.h"

extern std::atomic<int> g_renderWorldTime;
extern std::atomic<float> g_renderWorldPartial;
extern std::atomic<int> g_levelWorldTime;
extern std::atomic<unsigned long long> g_renderTimeCall;

namespace
{
    std::atomic<bool> s_farCull = false; // chunk culler sees the view distance (see hkCull)
    bool EyeLight(float out[2]); // block, sky light at the camera (defined with the light hook below)
    void HeldItem(PackRuntime::Frame& f); // held item for the handheld light (defined below)
    using namespace ModuleUtil;

    // exposure, contrast, saturation, temperature, tint, lift, shadows rgb, highlights rgb
    struct Look { float e, c, s, temp, tint, lift, sh[3], hi[3]; };
    const Look kLooks[] = {
        {1.00f, 1.00f, 1.00f, 0.0f, 0.0f, 0.00f, {0, 0, 0}, {0, 0, 0}},                         // Natural
        {1.03f, 1.06f, 1.12f, 0.7f, 0.0f, 0.00f, {0.02f, 0.00f, -0.02f}, {0.03f, 0.01f, -0.03f}}, // Warm
        {1.00f, 1.14f, 0.92f, 0.1f, 0.0f, 0.00f, {-0.03f, 0.01f, 0.05f}, {0.05f, 0.02f, -0.04f}}, // Cinematic
        {1.04f, 1.12f, 1.45f, 0.0f, 0.0f, 0.00f, {0, 0, 0}, {0, 0, 0}},                         // Vivid
        {1.00f, 1.06f, 0.88f, -0.7f, 0.0f, 0.00f, {-0.01f, 0.00f, 0.03f}, {0, 0, 0}},           // Cold
        {1.00f, 1.30f, 0.00f, 0.0f, 0.0f, 0.00f, {0, 0, 0}, {0, 0, 0}},                         // Noir
        {1.00f, 0.90f, 0.80f, 0.3f, 0.6f, 0.06f, {0.01f, 0.02f, 0.00f}, {0.03f, 0.02f, -0.02f}}, // Retro
        {1.02f, 1.08f, 1.20f, -0.2f, -0.4f, 0.00f, {0.03f, -0.01f, 0.05f}, {0.04f, 0.00f, 0.03f}}, // Dreamy
    };

    // Quality choice -> the pack's OptiFine profile (skipped when the pack has no such profile).
    // Keep saved quality indices 0..4 stable. The two extra presets are
    // Complementary-only overlays. No changes are written to the user's pack file.
    constexpr int kFastUltra = 5, kLaptop = 6;
    const char* kProfiles[] = {"POTATO", "LOW", "MEDIUM", "HIGH", "ULTRA", "ULTRA", "POTATO"};
    using Options = std::map<std::string, std::string>;
    const Options kFastOptions = {{"COLORED_LIGHTING", "128"}, {"RAIN_PUDDLES", "1"}, {"BLOCK_REFLECT_QUALITY", "1"},
                                  {"ANISOTROPIC_FILTER", "4"}, {"shadowDistance", "160.0"}};
    const Options kLaptopOptions = {{"COLORED_LIGHTING", "0"}, {"RAIN_PUDDLES", "0"}, {"BLOCK_REFLECT_QUALITY", "0"},
                                    {"WATER_REFLECT_QUALITY", "0"}, {"CLOUD_QUALITY", "0"}, {"SHADOW_QUALITY", "-1"},
                                    {"ENTITY_SHADOW", "-1"}, {"LIGHTSHAFT_QUALI_DEFINE", "0"}, {"ANISOTROPIC_FILTER", "0"},
                                    {"DETAIL_QUALITY", "0"}, {"shadowDistance", "64.0"}};
    void ApplyPreset(int quality, Options& options)
    {
        if (quality == kFastUltra || quality == kLaptop)
            for (const auto& [key, value] : quality == kFastUltra ? kFastOptions : kLaptopOptions) options[key] = value;
    }

    std::wstring PackFolder() { return Config::Directory() + L"shaderpacks\\"; }
    std::wstring CacheFolder() { return Config::Directory() + L"shadercache"; }

    std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

    // Options the runtime cannot honour (see OnFrame): forced, not offered in the pack's settings.
    const std::map<std::string, std::string> kForcedOptions = {{"WAVING_LAVA", "false"}, {"WORLD_SPACE_REFLECTIONS", "-1"}};

    // What the pack's own settings screen is built from, like Iris' Shader Pack Settings: its options (#define
    // lines), the screen layout of shaders.properties (screen=, screen.NAME=) and the names in lang/en_US.lang.
    struct PackUi
    {
        std::string pack;
        ShaderPack::Config cfg;
        std::map<std::string, std::string> lang;
        bool ok = false;
        std::string Lang(const std::string& key, const std::string& def = "") const
        {
            auto it = lang.find(key);
            return it == lang.end() ? def : it->second;
        }
    };
    // Minecraft formatting codes (section sign + one character) are dropped.
    std::string StripCodes(const std::string& s)
    {
        std::string out;
        for (size_t i = 0; i < s.size(); ++i)
        {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == 0xC2 && i + 2 < s.size() + 1 && static_cast<unsigned char>(s[i + 1]) == 0xA7) { i += 2; continue; }
            if (c == 0xA7) { ++i; continue; }
            out += s[i];
        }
        return out;
    }
    std::shared_ptr<PackUi> LoadPackUi(const std::string& pack)
    {
        auto ui = std::make_shared<PackUi>();
        ui->pack = pack;
        const std::wstring path = PackFolder() + Widen(pack);
        ShaderPack::Source src;
        const bool zip = path.size() > 4 && _wcsicmp(path.c_str() + path.size() - 4, L".zip") == 0;
        if (!(zip ? src.OpenZip(path) : src.OpenFolder(path))) return ui;
        std::string err;
        if (!ShaderPack::LoadConfig(src, "world0", {}, ui->cfg, err)) return ui;
        std::string text;
        if (src.Read("lang/en_US.lang", text) || src.Read("lang/en_us.lang", text))
        {
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line))
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                const size_t eq = line.find('=');
                if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
                ui->lang[line.substr(0, eq)] = StripCodes(line.substr(eq + 1));
            }
        }
        ui->ok = true;
        Log("shaders: pack settings of %s: %zu options, %zu names, main screen %s", pack.c_str(), ui->cfg.options.size(), ui->lang.size(),
            ui->cfg.props.count("screen") ? "yes" : "no");
        return ui;
    }
    std::string Narrow(const std::wstring& s)
    {
        std::string out;
        for (wchar_t c : s) out += c < 128 ? (char)c : '?';
        return out;
    }

    // Installed packs: .zip files and folders holding a "shaders" folder.
    std::vector<std::string> ListPacks()
    {
        std::vector<std::string> out;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((PackFolder() + L"*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return out;
        do
        {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            const bool dir = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            if (dir ? GetFileAttributesW((PackFolder() + name + L"\\shaders").c_str()) != INVALID_FILE_ATTRIBUTES
                    : name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".zip") == 0)
                out.push_back(Narrow(name));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(out.begin(), out.end());
        return out;
    }

    bool SplitHttpsUrl(const std::string& url, std::wstring& host, std::wstring& path)
    {
        if (url.rfind("https://", 0) != 0) return false;
        size_t slash = url.find('/', 8);
        if (slash == std::string::npos) return false;
        host = Widen(url.substr(8, slash - 8)), path = Widen(url.substr(slash));
        // Only Modrinth's own hosts.
        return host == L"cdn.modrinth.com" || host == L"api.modrinth.com";
    }

    // BlockSource::getBiome 0x140B785F0 (region, const BlockPos*) -> Biome* or null (the weather renderer's
    // lookup, 0x1405C5810). Region = Player +0xD8. Biome: temperature +0xA0, downfall +0xA4, rain/snow +0xE0.
    using GetBiomeFn = uintptr_t(__fastcall*)(uintptr_t region, const int* pos);
    GetBiomeFn s_getBiome = nullptr;

    uintptr_t BiomeAtPlayer()
    {
        static bool looked = false;
        if (!looked)
        {
            looked = true;
            s_getBiome = reinterpret_cast<GetBiomeFn>(Modules::FindPattern(
                "48 89 5C 24 10 57 48 83 EC 30 8B 42 08 48 8B D9 8B 0A 33 FF 89 4C 24 20 C1 F9 04 48 8B 53 50"));
            Log("shaders: getBiome %p", reinterpret_cast<void*>(s_getBiome));
        }
        const uintptr_t player = Game::LocalPlayer();
        uintptr_t region = 0;
        float eye[3];
        if (!s_getBiome || !player || !Game::Read(player + 0xD8, region) || !region || !Game::Read(player + 0x88, eye)) return 0;
        const int pos[3] = {(int)std::floor(eye[0]), (int)std::floor(eye[1] - 1.62f), (int)std::floor(eye[2])};
        return s_getBiome(region, pos);
    }

    // 1.1.5 biome ids (Biome* table 0x14190C450, legacy Java numbering, +128 = "mutated" variant) -> the
    // modern names Iris exposes as BIOME_* and the old categories (CAT_*).
    struct BiomeName { int id; const char* name; const char* category; };
    const BiomeName kBiomes[] = {
        {0, "OCEAN", "OCEAN"}, {1, "PLAINS", "PLAINS"}, {2, "DESERT", "DESERT"}, {3, "WINDSWEPT_HILLS", "EXTREME_HILLS"},
        {4, "FOREST", "FOREST"}, {5, "TAIGA", "TAIGA"}, {6, "SWAMP", "SWAMP"}, {7, "RIVER", "RIVER"},
        {8, "NETHER_WASTES", "NETHER"}, {9, "THE_END", "THE_END"}, {10, "FROZEN_OCEAN", "OCEAN"}, {11, "FROZEN_RIVER", "RIVER"},
        {12, "SNOWY_PLAINS", "ICY"}, {13, "SNOWY_PLAINS", "ICY"}, {14, "MUSHROOM_FIELDS", "MUSHROOM"}, {15, "MUSHROOM_FIELDS", "MUSHROOM"},
        {16, "BEACH", "BEACH"}, {17, "DESERT", "DESERT"}, {18, "FOREST", "FOREST"}, {19, "TAIGA", "TAIGA"},
        {20, "WINDSWEPT_HILLS", "EXTREME_HILLS"}, {21, "JUNGLE", "JUNGLE"}, {22, "JUNGLE", "JUNGLE"}, {23, "SPARSE_JUNGLE", "JUNGLE"},
        {24, "DEEP_OCEAN", "OCEAN"}, {25, "STONY_SHORE", "BEACH"}, {26, "SNOWY_BEACH", "BEACH"}, {27, "BIRCH_FOREST", "FOREST"},
        {28, "BIRCH_FOREST", "FOREST"}, {29, "DARK_FOREST", "FOREST"}, {30, "SNOWY_TAIGA", "TAIGA"}, {31, "SNOWY_TAIGA", "TAIGA"},
        {32, "OLD_GROWTH_PINE_TAIGA", "TAIGA"}, {33, "OLD_GROWTH_PINE_TAIGA", "TAIGA"}, {34, "WINDSWEPT_FOREST", "EXTREME_HILLS"},
        {35, "SAVANNA", "SAVANNA"}, {36, "SAVANNA_PLATEAU", "SAVANNA"}, {37, "BADLANDS", "MESA"}, {38, "WOODED_BADLANDS", "MESA"},
        {39, "BADLANDS", "MESA"},
        {129, "SUNFLOWER_PLAINS", "PLAINS"}, {131, "WINDSWEPT_GRAVELLY_HILLS", "EXTREME_HILLS"}, {132, "FLOWER_FOREST", "FOREST"},
        {140, "ICE_SPIKES", "ICY"}, {155, "OLD_GROWTH_BIRCH_FOREST", "FOREST"}, {156, "OLD_GROWTH_BIRCH_FOREST", "FOREST"},
        {160, "OLD_GROWTH_SPRUCE_TAIGA", "TAIGA"}, {161, "OLD_GROWTH_SPRUCE_TAIGA", "TAIGA"},
        {162, "WINDSWEPT_GRAVELLY_HILLS", "EXTREME_HILLS"}, {163, "WINDSWEPT_SAVANNA", "SAVANNA"}, {164, "WINDSWEPT_SAVANNA", "SAVANNA"},
        {165, "ERODED_BADLANDS", "MESA"},
    };
    const BiomeName* FindBiome(int id)
    {
        for (const BiomeName& b : kBiomes)
            if (b.id == id) return &b;
        return id >= 128 ? FindBiome(id - 128) : nullptr; // other mutated variants: their base biome
    }

    // Biome* -> id via the game's table (cached: the player stays in one biome most of the time).
    int BiomeIdOf(uintptr_t biome)
    {
        static uintptr_t lastPtr = 0;
        static int lastId = -1;
        if (biome == lastPtr) return lastId;
        const uintptr_t table = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + 0x190C450;
        int id = -1;
        for (int i = 0; i < 256 && id < 0; ++i)
        {
            uintptr_t e = 0;
            if (Game::Read(table + i * 8, e) && e == biome) id = i;
        }
        lastPtr = biome, lastId = id;
        return id;
    }

    class Shaders : public Module
    {
    public:
        enum
        {
            kStyle, kQuality,
            kPreset, kStrength, kBloom, kBloomAmount, kBloomThreshold, kVignette, kGrain, kSharpen, kBrightness, kContrast, kSaturation
        };
        Shaders() : Module("Shaders", "Color grading or a Java shader pack like Complementary", Category::Render)
        {
            warning = "Experimental · bugs may occur";
            settings.push_back(Setting::MakeChoice("Style", 0, {"Clawz look", "Shader pack"})
                                   .Descs({"Color grading, bloom and vignette on the game's image",
                                           "A Java shader pack (Iris format) on the game's image"}));
            settings.push_back(Setting::MakeChoice("Quality", 3, {"Potato", "Low", "Medium", "High", "Ultra", "Fast Ultra", "Laptop"}).Under(kStyle, 1));
            settings.push_back(Setting::MakeChoice("Look", 2, {"Natural", "Warm", "Cinematic", "Vivid", "Cold", "Noir", "Retro", "Dreamy"}).Under(kStyle, 0));
            settings.push_back(Setting::MakeSlider("Look strength", 100.f, 0.f, 100.f, "%.0f%%").Under(kStyle, 0));
            settings.push_back(Setting::MakeToggle("Bloom", true).Under(kStyle, 0));
            settings.push_back(Setting::MakeSlider("Bloom strength", 35.f, 0.f, 100.f, "%.0f%%").Under(kBloom).In("BLOOM", "Strength"));
            settings.push_back(Setting::MakeSlider("Bloom threshold", 65.f, 0.f, 100.f, "%.0f%%").Under(kBloom).In("BLOOM", "Threshold"));
            settings.push_back(Setting::MakeSlider("Vignette", 35.f, 0.f, 100.f, "%.0f%%").In("EFFECTS", "Vignette"));
            settings.push_back(Setting::MakeSlider("Film grain", 0.f, 0.f, 100.f, "%.0f%%").In("EFFECTS", "Grain"));
            settings.push_back(Setting::MakeSlider("Sharpen", 30.f, 0.f, 100.f, "%.0f%%").In("EFFECTS", "Sharpen"));
            settings.push_back(Setting::MakeSlider("Brightness", 100.f, 50.f, 150.f, "%.0f%%").In("ADJUST", "Brightness"));
            settings.push_back(Setting::MakeSlider("Contrast", 100.f, 50.f, 150.f, "%.0f%%").In("ADJUST", "Contrast"));
            settings.push_back(Setting::MakeSlider("Saturation", 100.f, 0.f, 200.f, "%.0f%%").In("ADJUST", "Saturation"));
        }
        // Under water LevelRendererPlayer cuts its view to the water fog, so the pack only got the nearest blocks
        // and drew its fog / sky behind them (an empty blue void). Java keeps the full view under water. While a
        // pack draws, both in-water branches take the air path:
        // - 0x1405B0480: view distance +0x428 = min(render distance, water fog end +0x3F0): the `je` after
        //   `cmp byte [rcx+0x671],0` made unconditional.
        // - 0x1405AF5F0: fog / culling distance +0x424 (RENDER_DISTANCE) forced to its minimum when +0x670 (eye in
        //   water): its `movzx edx, byte [rbx+0x670]` becomes `xor edx,edx`.
        static void SetFullSkyLight(bool on);
        static void FullView(bool on)
        {
            struct Patch { const char* sig; int offset; std::vector<uint8_t> off, on; uint8_t* at = nullptr; };
            static Patch s_patches[] = {
                {"80 B9 71 06 00 00 00 F3 0F 5C C2 F3 0F 11 44 24 20 74 20", 17, {0x74}, {0xEB}},
                {"FF 90 88 00 00 00 0F B6 93 70 06 00 00 0F 28 D8", 6, {0x0F, 0xB6, 0x93, 0x70, 0x06, 0x00, 0x00},
                 {0x31, 0xD2, 0x0F, 0x1F, 0x44, 0x00, 0x00}},
            };
            static bool s_tried = false, s_on = false;
            if (!s_tried)
            {
                s_tried = true;
                for (Patch& p : s_patches)
                {
                    if (uint8_t* at = Modules::FindPattern(p.sig)) p.at = at + p.offset;
                    else Log("shaders: underwater view patch not found (%s)", p.sig);
                }
            }
            s_farCull = on;
            if (on == s_on) return;
            for (Patch& p : s_patches)
                if (p.at) Modules::WriteBytes(p.at, on ? p.on : p.off);
            s_on = on;
        }

        ~Shaders() override
        {
            FullView(false);
            if (s_instance == this) s_instance = nullptr;
            m_cancel = true;
            if (m_download.joinable()) m_download.join();
            if (m_uiLoad.joinable()) m_uiLoad.join();
        }

        static inline Shaders* s_instance = nullptr;
        // Dev: clawz.page "spinstall" = the Install button (same path, render thread).
        void DebugInstall()
        {
            if (!m_download.joinable()) StartDownload();
        }

        bool PackMode() const { return settings[kStyle].choice == 1; }
        bool SettingVisible(int i) const override { return i == kStyle || (!PackMode() && i != kQuality); }
        bool Complementary() const { return m_pack.find("Complementary") != std::string::npos; }
        int Quality() const
        {
            const int q = std::clamp(settings[kQuality].choice, 0, kLaptop);
            return Complementary() || q < kFastUltra ? q : q == kLaptop ? 0 : 4;
        }

        const std::vector<std::string>& InstalledPacks()
        {
            const auto now = GetTickCount64();
            if (now >= m_nextScan)
            {
                m_packList = ListPacks();
                m_nextScan = now + 1000;
            }
            return m_packList;
        }
        std::vector<std::string> m_packList;
        ULONGLONG m_nextScan = 0;
        int m_appliedQuality = -1;
        bool m_rebuildOptions = true;
        Options m_overrides;
        std::wstring m_packPath, m_cachePath;
        bool m_measure = false;
        double m_measureAt = 0;
        void OnDisable() override
        {
            m_measure = false;
            FullView(false);
            SetFullSkyLight(false);
            PackRuntime::Deactivate();
        }

        void OnFrame() override
        {
            const bool drawing = PackMode() && PackRuntime::Drawing();
            FullView(drawing);
            SetFullSkyLight(drawing);
            if (!PackMode())
            {
                m_measure = false;
                PackRuntime::Deactivate();
                FrameLook();
                return;
            }
            AdoptInstalled();
            if (m_pack.empty())
            {
                const auto& packs = InstalledPacks();
                if (!packs.empty()) m_pack = packs.front();
            }
            if (m_pack.empty()) return;
            // The pack's own settings (shadow map from the game's chunks, see PackRuntime), with option overrides
            // like a user would set in Iris:
            // WAVING_LAVA off: it moves lava vertices by position, seamless on Java's fluid mesh, but Bedrock's
            // flowing lava has T-junctions (vertices on another quad's edge), so the waves opened see-through cracks.
            // Colored block lighting works through custom images. World-space reflections remain disabled.
            LoadUserOptions();
            // The user's changes are applied a moment after the last one (every change recompiles the pack).
            if (m_applied != m_user && GetTickCount64() - m_userChanged > 900)
            {
                m_applied = m_user;
                m_rebuildOptions = true;
            }
            // Dragging across the quality slider should start only one compile.
            if (m_appliedQuality != Quality() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                m_appliedQuality = Quality();
                m_rebuildOptions = true;
            }
            if (m_rebuildOptions)
            {
                m_overrides.clear();
                ApplyPreset(m_appliedQuality, m_overrides);
                for (const auto& [k, v] : m_applied) m_overrides[k] = v;
                for (const auto& [k, v] : kForcedOptions) m_overrides[k] = v;
                m_rebuildOptions = false;
            }
#ifdef CLAWZ_DEV
            Options overrides = m_overrides;
            // Dev: extra overrides from AC\Temp\clawz-packopts.txt (key=value lines), re-read once a second.
            {
                static std::map<std::string, std::string> s_devOptions;
                static ULONGLONG s_devRead = 0;
                if (GetTickCount64() - s_devRead > 1000)
                {
                    s_devRead = GetTickCount64();
                    s_devOptions.clear();
                    wchar_t temp[MAX_PATH];
                    GetTempPathW(MAX_PATH, temp);
                    std::ifstream in(std::wstring(temp) + L"clawz-packopts.txt");
                    std::string line;
                    while (std::getline(in, line))
                    {
                        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                        const size_t eq = line.find('=');
                        if (eq != std::string::npos && eq > 0) s_devOptions[line.substr(0, eq)] = line.substr(eq + 1);
                    }
                }
                for (const auto& [k, v] : s_devOptions) overrides[k] = v;
            }
#else
            const Options& overrides = m_overrides;
#endif
            PackRuntime::Load(m_packPath, m_cachePath, kProfiles[m_appliedQuality], overrides);
            PackRuntime::Frame f = GameState();
            f.fogColor[0] = f.fogColor[1] = f.fogColor[2] = 0.f;
            float rgba[4];
            // Clamped: the game's FOG_COLOR goes below zero at night when the camera looks steeply down (measured
            // -0.027, -0.015, 0.041 at pitch 62, midnight; its own shaders saturate the result). Java's fog and sky
            // colours are always 0..1, and Complementary takes pow() of skyColor: NaN on every terrain pixel.
            if (FogControl::GameColor(rgba))
                for (int i = 0; i < 3; ++i) f.fogColor[i] = std::isfinite(rgba[i]) ? std::clamp(rgba[i], 0.f, 1.f) : 0.f;
            // skyColor (the pack's ambient light) stays the sky's while the eye is in a fluid: the game's fog colour
            // turns into the water fog then (it was the deep blue below, so everything under water went purple).
            static float s_airSky[3] = {-1.f, 0.f, 0.f};
            if (f.eyeIn == 0 || s_airSky[0] < 0.f) memcpy(s_airSky, f.fogColor, sizeof s_airSky);
            memcpy(f.skyColor, s_airSky, sizeof s_airSky);
            // In a fluid Java's fogColor is the fluid's: water = the biome water fog colour (0x050533) brightened
            // by water vision to a max channel of 1 after a few seconds under water, lava (0.6, 0.1, 0). The pack
            // tints its underwater fog with it (WATERCOLOR_MODE 3); the game's air fog colour made it grey-green.
            if (f.eyeIn == 1) f.fogColor[0] = 0.1f, f.fogColor[1] = 0.1f, f.fogColor[2] = 1.f;
            else if (f.eyeIn == 2) f.fogColor[0] = 0.6f, f.fogColor[1] = 0.1f, f.fogColor[2] = 0.f;
            Post::SetPack(f);
            // Also before the pack is ready: its first frame has the terrain already.
            if (PackRuntime::GetStatus() != PackRuntime::Status::Failed) ChunkCapture::SetWanted(true);
            if (m_measure)
            {
                if (!InWorldInput() || PackRuntime::GetStatus() != PackRuntime::Status::Ready) m_measureAt = 0;
                else if (!m_measureAt) m_measureAt = ImGui::GetTime() + 1.5;
                else if (ImGui::GetTime() >= m_measureAt)
                {
                    PackRuntime::DebugPerf(120);
                    m_measure = false;
                }
            }
            // The pack draws its own fog (like under Iris): the game's distance fog would leave a grey band where
            // the world meets the pack's sky.
            if (PackRuntime::Drawing()) FogControl::NoFog(1);
        }

        bool SettingsPageFirst() const override { return false; }
        void PresetRow(float width)
        {
            static const std::vector<int> standard = {0, 1, 2, 3, 4};
            static const std::vector<int> custom = {kLaptop, 0, 1, 2, 3, kFastUltra, 4};
            const auto& order = Complementary() ? custom : standard;
            auto& quality = settings[kQuality];
            std::vector<const char*> names;
            for (int q : order) names.push_back(quality.choices[q]);
            const int current = int(std::find(order.begin(), order.end(), Quality()) - order.begin());
            const int picked = Theme::ValueRow("spquality", "Quality", names, current, width);
            if (picked != current) quality.choice = order[picked];
            if (!Complementary()) return;
            static const char* tips[] = {
                "Simple lighting and reflections for older PCs.", "Short shadows and simpler surfaces.",
                "Balanced shadows and reflections.", "Detailed reflections without colored block lights.",
                "Long shadows and colored light up to 8 chunks away.",
                "Nearby colored light, smaller puddles and shorter shadows.",
                "Sky reflections only, no real-time shadows or puddles."
            };
            ImGui::TextWrapped("%s", tips[Quality()]);
            const double ms = PackRuntime::LastGpuMs();
            if (ms > 0 && !PackRuntime::Measuring())
            {
                const int target = Theme::ValueRow("sptarget", "FPS goal", {"60", "90", "120", "144"}, m_goal, width);
                m_goal = target;
                static const int goals[] = {60, 90, 120, 144};
                // Reserve part of the frame for the game and UI. Offer one step
                // at a time, never silently change quality or impose a frame cap.
                if (ms > 800.0 / goals[target] && picked > 0)
                {
                    std::string label = std::string("Try ") + names[picked - 1];
                    if (Theme::Button("spsuggest", label.c_str(), 0, width)) quality.choice = order[picked - 1];
                }
                else ImGui::TextWrapped("%s", picked ? "Shader time fits this goal. Game and display limits still apply."
                                                      : "Already using the lightest preset.");
            }
        }
        void OnSettingsPage(float width) override
        {
            if (!PackMode()) return;
            AdoptInstalled();
            if (!m_pack.empty()) PresetRow(width);
            Theme::Section("SHADER PACK");
            std::string status;
            const PackRuntime::Status st = PackRuntime::GetStatus(&status);
            const auto& packs = InstalledPacks();
            for (const std::string& p : packs)
            {
                const bool active = p == m_pack;
                const char* desc = !active                              ? "Click to use"
                                   : !enabled                           ? "Selected · turn Shaders on to use it"
                                   : st == PackRuntime::Status::Ready   ? "Active"
                                   : st == PackRuntime::Status::Failed  ? "Failed, click to retry"
                                   : st == PackRuntime::Status::Compiling ? "Compiling…"
                                                                          : "Loading…";
                float& hover = m_hover[p];
                if (Theme::ListRow(("sp" + p).c_str(), p.c_str(), desc, active ? IM_COL32(110, 200, 120, 255) : IM_COL32(120, 120, 130, 255),
                                   hover, width, false) == 1)
                {
                    if (!active) m_pack = p;
                    else if (st == PackRuntime::Status::Failed) PackRuntime::Deactivate(); // next frame loads it again
                }
            }
            if (enabled && !status.empty() && (st == PackRuntime::Status::Compiling || st == PackRuntime::Status::Failed))
                ImGui::TextWrapped("%s", status.c_str());

            const bool haveComplementary =
                std::any_of(packs.begin(), packs.end(), [](const std::string& p) { return p.find("Complementary") != std::string::npos; });
            std::string state;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                state = m_state;
            }
            const bool busy = m_download.joinable() && !m_done;
            if (m_download.joinable() && m_done) m_download.join();
            if (!haveComplementary || busy || !state.empty())
            {
                const char* desc = busy ? state.c_str() : !state.empty() ? state.c_str()
                                                                         : "By EminGT, from its official Modrinth page (tested version, hash-checked)";
                if (Theme::ActionCard("spget", "Complementary Unbound", desc, busy ? nullptr : "Install", nullptr, width) == 1 && !busy)
                    StartDownload();
            }
            ImGui::TextDisabled("Packs go in LocalState\\shaderpacks (.zip or folder).");
            if (!GpuInfo::Stronger().empty())
            {
                // Laptops: Windows put Minecraft on the built-in GPU.
                const std::string game = Narrow(GpuInfo::Game()), strong = Narrow(GpuInfo::Stronger());
                ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(240, 180, 70, 255));
                ImGui::TextWrapped("Minecraft runs on %s, not on your faster %s. In Windows Settings > System > Display > Graphics, "
                                   "set Minecraft to High performance, then restart the game.", game.c_str(), strong.c_str());
                ImGui::PopStyleColor();
            }
            if (enabled && st == PackRuntime::Status::Ready)
            {
                const bool measuring = PackRuntime::Measuring();
                const char* desc = m_measure ? "Close the menu and face the slow view" :
                                   measuring ? "Measuring 120 frames" : "Time the next 120 gameplay frames";
                if (Theme::ActionCard("spperf", "Shader performance", desc, measuring ? nullptr : m_measure ? "Cancel" : "Measure",
                                      nullptr, width) == 1 && !measuring)
                    m_measure = !m_measure, m_measureAt = 0;
                if (!m_measure && !PackRuntime::PerfSummary().empty())
                    ImGui::TextWrapped("%s", PackRuntime::PerfSummary().c_str());
            }
            PackSettings(width);
        }

        // ---- the pack's own settings (Iris: Shader Pack Settings) -----------------------------------------------
        std::wstring UserOptionsFile() const { return PackFolder() + Widen(m_pack) + L".txt"; } // same file as Iris: <pack>.txt
        void LoadUserOptions()
        {
            if (m_userPack == m_pack) return;
            m_userPack = m_pack;
            m_appliedQuality = Quality();
            m_packPath = PackFolder() + Widen(m_pack);
            m_cachePath = CacheFolder();
            m_rebuildOptions = true;
            m_user.clear(), m_screen.clear();
            std::ifstream in(UserOptionsFile());
            std::string line;
            while (std::getline(in, line))
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                const size_t eq = line.find('=');
                if (!line.empty() && line[0] != '#' && eq != std::string::npos && eq > 0) m_user[line.substr(0, eq)] = line.substr(eq + 1);
            }
            m_applied = m_user;
        }
        void SaveUserOptions()
        {
            m_userChanged = GetTickCount64();
            if (m_user.empty())
            {
                DeleteFileW(UserOptionsFile().c_str());
                return;
            }
            std::ofstream out(UserOptionsFile(), std::ios::trunc);
            for (const auto& [k, v] : m_user) out << k << "=" << v << "\n";
        }
        void SetUserOption(const std::string& name, const std::string& value, const std::string& def)
        {
            if (value == def) m_user.erase(name);
            else m_user[name] = value;
            SaveUserOptions();
        }
        std::shared_ptr<PackUi> PackUiFor(const std::string& pack)
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_ui && m_ui->pack == pack) return m_ui;
                if (m_uiLoading) return nullptr;
                m_uiLoading = true;
            }
            if (m_uiLoad.joinable()) m_uiLoad.join();
            m_uiLoad = std::thread([this, pack] {
                std::shared_ptr<PackUi> ui = LoadPackUi(pack);
                std::lock_guard<std::mutex> lock(m_mutex);
                m_ui = ui, m_uiLoading = false;
            });
            return nullptr;
        }
        void PackSettings(float width)
        {
            if (m_pack.empty()) return;
            LoadUserOptions();
            Theme::Section("PACK SETTINGS");
            const std::shared_ptr<PackUi> ui = PackUiFor(m_pack);
            if (!ui)
            {
                ImGui::TextDisabled("Reading the pack's settings...");
                return;
            }
            if (!ui->ok || !ui->cfg.props.count("screen"))
            {
                ImGui::TextDisabled("This pack has no settings screen.");
                return;
            }
            // Values without the user's changes: the pack's defaults with the Quality profile on top.
            Options profile = ShaderPack::ResolveProfile(ui->cfg, kProfiles[Quality()]);
            ApplyPreset(Quality(), profile);
            if (Complementary())
            {
                m_advanced = Theme::ValueRow("spmode", "Controls", {"Simple", "Advanced"}, m_advanced, width) != 0;
                if (!m_advanced)
                {
                    SimpleOptions(*ui, profile, width);
                    return;
                }
            }
            while (!m_screen.empty() && !ui->cfg.props.count("screen." + m_screen.back())) m_screen.pop_back();
            if (!m_screen.empty())
            {
                const std::string title = ui->Lang("screen." + m_screen.back(), m_screen.back());
                if (Theme::ListRow("spback", "Back", title.c_str(), IM_COL32(120, 120, 130, 255), m_hover["#back"], width, false) == 1)
                {
                    m_screen.pop_back();
                    return;
                }
            }
            std::istringstream items(ui->cfg.Prop(m_screen.empty() ? "screen" : "screen." + m_screen.back()));
            std::string item, open;
            int shown = 0;
            while (items >> item)
            {
                if (item.size() > 2 && item.front() == '[' && item.back() == ']')
                {
                    const std::string name = item.substr(1, item.size() - 2);
                    if (!ui->cfg.props.count("screen." + name)) continue;
                    const std::string title = ui->Lang("screen." + name, name);
                    if (Theme::ListRow(("spscr" + name).c_str(), title.c_str(), "Open", Theme::Accent(), m_hover["[" + name], width, false) == 1) open = name;
                    ++shown;
                    continue;
                }
                auto it = ui->cfg.options.find(item);
                if (it == ui->cfg.options.end() || kForcedOptions.count(item)) continue; // <empty>, <profile>, info lines, unsupported
                const ShaderPack::Option& o = it->second;
                const std::string title = ui->Lang("option." + item, item), id = "spopt" + item;
                auto prof = profile.find(item);
                auto user = m_user.find(item);
                if (o.toggle)
                {
                    const std::string def = prof != profile.end() ? prof->second : o.enabled ? "true" : "false";
                    const bool on = (user != m_user.end() ? user->second : def) == "true";
                    if (Theme::ToggleRow(id.c_str(), title.c_str(), nullptr, on, width)) SetUserOption(item, on ? "false" : "true", def);
                    ++shown;
                    continue;
                }
                if (o.values.size() < 2) continue;
                const std::string def = prof != profile.end() ? prof->second : o.value;
                const std::string& value = user != m_user.end() ? user->second : def;
                std::vector<std::string> names;
                int index = 0;
                auto values = o.values;
                // Some packs omit the disabled value from their list of steps.
                if (item == "COLORED_LIGHTING" && std::find(values.begin(), values.end(), "0") == values.end())
                    values.insert(values.begin(), "0");
                for (size_t i = 0; i < values.size(); ++i)
                {
                    if (values[i] == value) index = static_cast<int>(i);
                    names.push_back(ui->Lang("value." + item + "." + values[i], ui->Lang("prefix." + item) + values[i] + ui->Lang("suffix." + item)));
                }
                std::vector<const char*> labels;
                for (const std::string& n : names) labels.push_back(n.c_str());
                const int picked = Theme::ValueRow(id.c_str(), title.c_str(), labels, index, width);
                if (picked != index) SetUserOption(item, values[picked], def);
                ++shown;
            }
            if (!open.empty()) m_screen.push_back(open);
            if (!shown) ImGui::TextDisabled("Nothing to change here.");
            if (!m_user.empty())
            {
                if (m_applied != m_user) ImGui::TextDisabled("Applying...");
                if (Theme::Button("spreset", "Reset pack settings", 0, width)) m_user.clear(), SaveUserOptions();
            }
        }

        void SimpleOptions(const PackUi& ui, const Options& profile, float width)
        {
            auto value = [&](const char* key) {
                if (auto it = m_user.find(key); it != m_user.end()) return it->second;
                if (auto it = profile.find(key); it != profile.end()) return it->second;
                return std::string();
            };
            auto row = [&](const char* key, const char* title, std::initializer_list<std::pair<const char*, const char*>> choices) {
                auto opt = ui.cfg.options.find(key);
                if (opt == ui.cfg.options.end()) return;
                const std::string def = profile.count(key) ? profile.at(key) : opt->second.value;
                const auto& steps = opt->second.values;
                std::vector<const char*> labels, values;
                int selected = -1;
                const std::string current = m_user.count(key) ? m_user.at(key) : def;
                for (auto [v, label] : choices)
                {
                    if (std::find(steps.begin(), steps.end(), v) == steps.end() && opt->second.value != v && def != v) continue;
                    if (current == v) selected = int(labels.size());
                    labels.push_back(label), values.push_back(v);
                }
                if (labels.size() < 2) return;
                if (selected < 0) selected = int(labels.size()), labels.push_back("Custom");
                const int pick = Theme::ValueRow(key, title, labels, selected, width);
                if (pick != selected && pick < int(values.size())) SetUserOption(key, values[pick], def);
            };
            row("SHADOW_QUALITY", "Shadows", {{"-1","Off"},{"0","Fast"},{"2","Normal"},{"3","High"}});
            if (value("SHADOW_QUALITY") != "-1")
                row("COLORED_LIGHTING", "Colored lights", {{"0","Off"},{"128","4 chunks"},{"192","6 chunks"},{"256","8 chunks"}});
            row("WATER_REFLECT_QUALITY", "Water reflections", {{"-1","Off"},{"0","Sky"},{"1","Fast"},{"2","Full"}});
            row("BLOCK_REFLECT_QUALITY", "Shiny surfaces", {{"0","Off"},{"1","Highlights"},{"3","Reflections"}});
            if (value("BLOCK_REFLECT_QUALITY") != "0")
                row("RAIN_PUDDLES", "Wet ground during rain", {{"0","Off"},{"1","Puddles"},{"2","Full"}});
            row("CLOUD_QUALITY", "Cloud detail", {{"0","Off"},{"1","Low"},{"2","Medium"},{"3","High"}});
            ImGui::TextWrapped("For more FPS in rain, try Highlights or turn off wet ground. Rain stays visible.");
            if (!m_user.empty())
            {
                ImGui::TextWrapped("Custom settings override the preset.");
                if (Theme::Button("spclear", "Reset all pack changes", 0, width)) m_user.clear(), SaveUserOptions();
            }
            if (m_applied != m_user) ImGui::TextDisabled("Applying...");
        }

        void WriteExtra(std::string& out) override
        {
            if (!m_pack.empty()) out += "x:pack=" + m_pack + "\n"; // extras need the x: prefix or the loader drops them (the choice was never restored)
        }
        void ReadExtra(const char* key, const char* value) override
        {
            if (!strcmp(key, "pack")) m_pack = value;
        }

    private:
        std::string m_pack;
        bool m_advanced = false;
        int m_goal = 0;
        std::map<std::string, float> m_hover;
        // The pack's own settings: the user's changes (saved in shaderpacks\<pack>.txt), what is compiled now, the screen path.
        std::map<std::string, std::string> m_user, m_applied;
        std::string m_userPack;
        ULONGLONG m_userChanged = 0;
        std::vector<std::string> m_screen;
        std::shared_ptr<PackUi> m_ui;
        bool m_uiLoading = false;
        std::thread m_uiLoad;
        std::thread m_download;
        std::atomic<bool> m_cancel = false, m_done = false;
        std::mutex m_mutex;
        std::string m_state, m_installed;

    public:
        // Dev: clawz.page packopt:NAME=value (empty value = back to default), packscreen:NAME (empty = main screen).
        void DebugOption(const std::string& text)
        {
            const size_t eq = text.find('=');
            if (eq == std::string::npos) return;
            LoadUserOptions();
            if (eq + 1 == text.size()) m_user.erase(text.substr(0, eq));
            else m_user[text.substr(0, eq)] = text.substr(eq + 1);
            SaveUserOptions();
        }
        void DebugScreen(const std::string& name)
        {
            m_screen.clear();
            if (!name.empty()) m_screen.push_back(name);
        }
        // Dev: clawz.page packsel:<file in shaderpacks> switches the pack like the list does.
        void DebugSelect(const std::string& name)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_installed = name;
        }

    private:
        void AdoptInstalled()
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_installed.empty()) return;
            m_nextScan = 0;
            m_pack = m_installed, m_installed.clear();
            PackRuntime::Deactivate(); // same name as a pack that failed (e.g. deleted earlier): load the new file fresh
        }

        void SetState(const std::string& s)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_state = s;
        }

        void StartDownload()
        {
            m_done = false;
            m_cancel = false;
            SetState("Downloading from Modrinth…");
            m_download = std::thread([this] {
                Download();
                m_done = true;
            });
        }

        // The tested Complementary Unbound release, straight from Modrinth's CDN, accepted only when its SHA-512
        // matches (same file as Modrinth's own hash for version 6R8q1g3h). Bump all three together after testing.
        static constexpr const wchar_t* kPackPath = L"/data/R6NEzAwj/versions/6R8q1g3h/ComplementaryUnbound_r5.10.1.zip";
        static constexpr const char* kPackName = "ComplementaryUnbound_r5.10.1.zip";
        static constexpr const char* kPackSha512 =
            "a4dd92aad49c96db70c12e5958febb45aea39db9d05705b9e7cab564c3e24c7b41ed39ce900a955747f2505728198b996320117429a26854781ec47264dbad02";

        static std::string Sha512Hex(const std::string& data)
        {
            BCRYPT_ALG_HANDLE alg = nullptr;
            BCRYPT_HASH_HANDLE hash = nullptr;
            unsigned char digest[64];
            std::string out;
            if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA512_ALGORITHM, nullptr, 0) == 0)
            {
                if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0 &&
                    BCryptHashData(hash, (PUCHAR)data.data(), (ULONG)data.size(), 0) == 0 && BCryptFinishHash(hash, digest, 64, 0) == 0)
                {
                    char hex[3];
                    for (unsigned char b : digest) snprintf(hex, sizeof hex, "%02x", b), out += hex;
                }
                if (hash) BCryptDestroyHash(hash);
                BCryptCloseAlgorithmProvider(alg, 0);
            }
            return out;
        }

        void Download()
        {
            const std::string name = kPackName;
            std::wstring host = L"cdn.modrinth.com", path = kPackPath;
            Http::Response file;
            for (int hop = 0; hop < 3; ++hop)
            {
                file = Http::Response{};
                if (!Http::Get(host, path, L"", file, 64u << 20, &m_cancel)) break;
                if (file.status / 100 != 3 || file.location.empty() || !SplitHttpsUrl(Narrow(file.location), host, path)) break;
            }
            if (m_cancel) return;
            if (file.status != 200 || file.body.size() < 1024)
            {
                SetState("Download failed (" + std::to_string(file.status ? file.status : file.error) + "). Try again.");
                return;
            }
            if (Sha512Hex(file.body) != kPackSha512)
            {
                Log("shaders: download rejected, SHA-512 mismatch (%zu bytes)", file.body.size());
                SetState("The downloaded file didn't match the tested version, so it wasn't installed.");
                return;
            }
            CreateDirectoryW(PackFolder().c_str(), nullptr);
            const std::wstring target = PackFolder() + Widen(name), part = target + L".part";
            {
                std::ofstream o(part, std::ios::binary);
                o.write(file.body.data(), (std::streamsize)file.body.size());
                if (!o)
                {
                    SetState("Could not save the pack.");
                    return;
                }
            }
            if (!MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                SetState("Could not save the pack.");
                return;
            }
            Log("shaders: installed %s (%zu bytes)", name.c_str(), file.body.size());
            std::lock_guard<std::mutex> lock(m_mutex);
            m_installed = name; // picked up on the render thread
            m_state.clear();
        }

        PackRuntime::Frame GameState()
        {
            PackRuntime::Frame f{};
            f.worldTime = g_renderWorldTime >= 0 ? g_renderWorldTime.load() : 6000;
            f.worldTimePartial = g_renderWorldTime >= 0 ? g_renderWorldPartial.load() : 0.f;
            // The render thread stopped asking (under water: no sky pass) and Time Changer is off: the last
            // render-thread time would stay frozen, so take the level time the game logic sees.
            static const Module* s_timeChanger = [] {
                for (const Module* m : Modules::All())
                    if (!strcmp(m->name, "Time Changer")) return m;
                return static_cast<const Module*>(nullptr);
            }();
            if ((!s_timeChanger || !s_timeChanger->enabled) && g_levelWorldTime >= 0 && GetTickCount64() - g_renderTimeCall.load() > 250)
                f.worldTime = g_levelWorldTime.load(), f.worldTimePartial = 0.f;
            f.frameTime = ImGui::GetIO().DeltaTime;
            EyeLight(f.eyeLight);
            HeldItem(f);
#ifdef CLAWZ_DEV
            {
                static float logged[2] = {-1.f, -1.f};
                if (f.eyeLight[0] != logged[0] || f.eyeLight[1] != logged[1])
                    logged[0] = f.eyeLight[0], logged[1] = f.eyeLight[1], Log("shaders: eye light block %.0f sky %.0f", logged[0], logged[1]);
            }
#endif
            {
                static uintptr_t constant = 0;
                if (!constant) constant = Game::FindShaderConstant("PerFrameConstants", "RENDER_DISTANCE");
                float* data = nullptr;
                float rd = 0.f;
                if (constant && Game::Read(constant + 0x40, data) && data && Game::Read(data, &rd, sizeof rd) && rd > 16.f && rd < 4096.f) f.renderDistance = rd;
            }
            // LevelRendererPlayer (the `lr` of renderSky / the rain tick): dimension +0x688 (id +0x12C, weather
            // +0x188: rain current +0x30, lightning current +0x3C), camera below water +0x671.
            if (const uintptr_t lrp = Packs::LevelRendererPlayer())
            {
                const uintptr_t lr = lrp;
                uintptr_t dim = 0, weather = 0;
                uint8_t water = 0, inWater = 0, inLava = 0;
                int id = 0;
                if (Game::Read(lr + 0x688, dim) && dim)
                {
                    if (Game::Read(dim + 0x12C, id)) f.dimension = std::clamp(id, 0, 2);
                    float rain = 0.f, lightning = 0.f;
                    if (Game::Read(dim + 0x188, weather) && weather && Game::Read(weather + 0x30, rain) && Game::Read(weather + 0x3C, lightning))
                        f.rain = std::clamp(rain, 0.f, 1.f), f.thunder = std::clamp(lightning, 0.f, 1.f);
                }
                // Camera block material (0x1405AFC40 per frame from the camera position +0x57C): +0x670 water,
                // +0x672 lava, +0x671 either.
                if (Game::Read(lr + 0x671, water) && water && Game::Read(lr + 0x670, inWater) && Game::Read(lr + 0x672, inLava))
                    f.eyeIn = inLava ? 2 : inWater ? 1 : 0;
                // In a fluid the game shrinks RENDER_DISTANCE (water: 40 blocks) to fake its fog; Java keeps the
                // real view distance there (`far`) and the pack draws its own water fog. Keep the value from air.
                static float s_airRenderDistance = 0.f;
                if (f.eyeIn == 0) s_airRenderDistance = f.renderDistance;
                else if (s_airRenderDistance > 0.f) f.renderDistance = s_airRenderDistance;
                static uintptr_t loggedDim = 1, loggedWeather = 1;
                if (dim != loggedDim || weather != loggedWeather)
                    Log("shaders: dimension %p weather %p", (void*)(loggedDim = dim), (void*)(loggedWeather = weather));
            }
            // Biome under the player: name via its id, temperature +0xA0, downfall +0xA4, rain/snow at all +0xE0
            // (snow at temperature <= 0.15, the weather renderer's test).
            if (const uintptr_t b = BiomeAtPlayer())
            {
                float temp = 0.8f, downfall = 0.4f;
                uint8_t wet = 1;
                if (Game::Read(b + 0xA0, temp) && Game::Read(b + 0xA4, downfall) && Game::Read(b + 0xE0, wet))
                {
                    f.temperature = temp, f.rainfall = downfall;
                    f.precipitation = !wet ? 0 : temp <= 0.15f ? 2 : 1;
                }
                if (const BiomeName* n = FindBiome(BiomeIdOf(b))) f.biome = n->name, f.category = n->category;
            }
            return f;
        }

        void FrameLook()
        {
            const Look& l = kLooks[std::clamp(settings[kPreset].choice, 0, IM_ARRAYSIZE(kLooks) - 1)];
            const float k = settings[kStrength].value / 100.f;
            auto mix = [k](float neutral, float v) { return neutral + (v - neutral) * k; };
            Post::Grade g;
            g.exposure = mix(1.f, l.e) * settings[kBrightness].value / 100.f;
            g.contrast = mix(1.f, l.c) * settings[kContrast].value / 100.f;
            g.saturation = mix(1.f, l.s) * settings[kSaturation].value / 100.f;
            g.temperature = mix(0.f, l.temp), g.tint = mix(0.f, l.tint), g.lift = mix(0.f, l.lift);
            for (int i = 0; i < 3; ++i) g.shadows[i] = mix(0.f, l.sh[i]), g.highlights[i] = mix(0.f, l.hi[i]);
            g.bloom = settings[kBloom].on ? settings[kBloomAmount].value / 100.f * 0.9f : 0.f;
            g.bloomThreshold = 0.35f + settings[kBloomThreshold].value / 100.f * 0.55f;
            g.vignette = settings[kVignette].value / 100.f;
            g.grain = settings[kGrain].value / 100.f;
            g.sharpen = settings[kSharpen].value / 100.f;
            Post::SetGrade(g);
        }
    };
}

// The held item for the pack's handheld light (Iris heldItemId / heldBlockLightValue / currentRenderedItemId).
// Block items (id < 256): the block's legacy name (Block::mBlocks[id] +0x30, block.properties names) and its light
// emission from Block::mLightEmission[256] (uint8, .data @0x141938840; found by value: torch 14, glowstone 15,
// lit pumpkin 15, lit redstone torch 7, sea lantern 15, stone 0). Bedrock names that differ from Java's item names
// are mapped (item.properties lists Java names); buckets keep their contents in aux (8/9 water, 10/11 lava).
char g_heldOverride[48] = {}; // dev: clawz.page held:<java item name>=<light>
int g_heldOverrideLight = 0;
namespace
{
    void HeldItem(PackRuntime::Frame& f)
    {
        f.heldItem[0] = f.heldBlock[0] = 0, f.heldLight = 0.f;
        Game::Stack st;
        if (!Game::HeldStack(st)) return;
        std::string name = st.name;
        for (const char* prefix : {"tile.", "item."})
            if (name.rfind(prefix, 0) == 0) name = name.substr(strlen(prefix));
        const uintptr_t image = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        if (st.id > 0 && st.id < 256)
        {
            uintptr_t block = 0;
            if (Game::Read(image + 0x190CDE0 + st.id * 8, block) && block) // Block::mBlocks[256] @0x14190CDE0
            {
                uint64_t size = 0, cap = 0;
                char buf[48] = {};
                uintptr_t data = block + 0x30;
                if (Game::Read(block + 0x30 + 0x10, size) && Game::Read(block + 0x30 + 0x18, cap) && size < sizeof buf &&
                    (cap <= 15 || Game::Read(block + 0x30, data)) && Game::Read(reinterpret_cast<const void*>(data), buf, (size_t)size))
                    strncpy_s(f.heldBlock, buf, _TRUNCATE), name = buf;
            }
            uint8_t light = 0;
            if (Game::Read(image + 0x1938840 + st.id, light) && light <= 15) f.heldLight = light;
        }
        if (name == "bucket" && (st.aux == 10 || st.aux == 11)) name = "lava_bucket";
        else if (name == "bucket" && (st.aux == 8 || st.aux == 9)) name = "water_bucket";
        static const std::pair<const char*, const char*> kJava[] = {
            {"lit_pumpkin", "jack_o_lantern"}, {"seaLantern", "sea_lantern"}, {"magma", "magma_block"},
            {"lit_redstone_torch", "redstone_torch"}, {"unlit_redstone_torch", "redstone_torch"}, {"lightgem", "glowstone"}};
        for (const auto& [bedrock, java] : kJava)
            if (name == bedrock) { name = java; break; }
        strncpy_s(f.heldItem, name.c_str(), _TRUNCATE);
#ifdef CLAWZ_DEV
        if (g_heldOverride[0]) strncpy_s(f.heldItem, g_heldOverride, _TRUNCATE), f.heldLight = (float)g_heldOverrideLight;
        static std::string logged;
        if (logged != name) logged = name, Log("shaders: held %s (id %d aux %d, block %s, light %.0f)", name.c_str(), st.id, st.aux, f.heldBlock, f.heldLight);
#endif
    }
}

// How far chunks are drawn. The render chunk flood fill 0x1405A51C0 (called by 0x1405A4E90 (culler = lr +0x698, ...,
// bool eye in water) once a frame from the per-frame update 0x1405B0550) drops every chunk farther than lr +0x3F0
// (+13.9 blocks) from the camera. That is a copy of the game's fog end +0x3F8: at 256 blocks of view 182 in rain, 117 in
// a thunderstorm, a few under water, and it takes half a minute to recover. A pack replaces that fog, so the land ended
// in plain view. While one draws, the culler sees the view distance +0x428 instead (the game's fog keeps +0x3F0).
// The game measures a ball around the camera, the packs' border fog (made for Java) a cylinder: from high up the ball
// reaches less of the ground than the fog covers. It is widened to cut a circle of the full distance at sea level.
namespace
{
    using CullFn = void(__fastcall*)(uintptr_t culler, void* a2, void* a3, uint8_t eyeInWater);
    CullFn oCull = nullptr;
    void __fastcall hkCull(uintptr_t culler, void* a2, void* a3, uint8_t eyeInWater)
    {
        uintptr_t lr = 0;
        float radius = 0.f, view = 0.f, eye[3] = {};
        const bool widen = s_farCull.load(std::memory_order_relaxed) && Game::Read(culler + 0x9D0, lr) && lr &&
                           Game::Read(lr + 0x3F0, radius) && Game::Read(lr + 0x428, view) && Game::Read(lr + 0x57C, eye);
        if (widen) *reinterpret_cast<float*>(lr + 0x3F0) = std::hypot((std::max)(view, radius), (std::max)(eye[1] - 56.f, 0.f));
        oCull(culler, a2, a3, eyeInWater);
        if (widen) *reinterpret_cast<float*>(lr + 0x3F0) = radius;
    }
}

// Shadow casters out of view. The flood fill 0x1405A51C0 walks from the camera's chunk through open faces to every
// chunk inside the view frustum (5 planes at culler +0x1C, 0x40 apart: nx ny nz d, relative to the camera at +0x41C,
// against -13.86 = minus a chunk's half diagonal), queues rebuilds and adds what has a mesh to the draw lists (a
// vector of RenderChunk* per terrain layer at lr +0x10). A pack's shadow map also needs the chunks behind the player:
// while one is drawn, another search runs first, with a box of the shadow distance for a frustum. What only that one
// found is drawn after the visible chunks, an eighth of it per frame: ChunkCapture keeps every mesh it has seen, each
// chunk just has to come by now and then to stay up to date.
// The game's own search runs last and unchanged. One search for both (the box as the second frustum the culler has
// at +0x428) lost visible chunks: it enters each chunk once, and the face it comes in through decides where it can go
// on, so a way round through chunks out of view could cut off a visible one. What the last search marks as reached
// also decides which mobs and chests are drawn (0x1405AF340).
namespace
{
    using FloodFn = void(__fastcall*)(uintptr_t culler, float* camera, uint8_t a3, uint8_t a4);
    FloodFn oFlood = nullptr;
    std::atomic<bool> s_shadowCull = true; // dev A/B: clawz.page shadowcull:0/1

    constexpr int kLayers = 13;
    struct ChunkList { uintptr_t *begin, *end, *cap; };
    struct SearchGrid // culler +0x838; a cell: +6 flags (2 = reached), +7 the search that wrote them
    {
        uint8_t (*begin)[8];
        void *end, *cap;
        uint32_t mask;
        uint8_t shiftZ, shiftY;
    };
    struct ChunkAt
    {
        int x, y, z;
        explicit ChunkAt(uintptr_t chunk)
        {
            const int* origin = reinterpret_cast<const int*>(chunk + 0x14);
            x = origin[0] >> 4, y = origin[1] >> 4, z = origin[2] >> 4;
        }
    };

    // The box search. Leaves the lists as it filled them, everything else as it was.
    void FindCasters(uintptr_t culler, uintptr_t lr, float* camera, uint8_t a3, uint8_t a4, float reach)
    {
        static const float kBox[5][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, 1, 0}};
        float view[5][4];
        auto plane = [&](int i) { return reinterpret_cast<float*>(culler + 0x1C + i * 0x40); };
        for (int i = 0; i < 5; ++i)
        {
            const float box[4] = {kBox[i][0], kBox[i][1], kBox[i][2], reach};
            memcpy(view[i], plane(i), sizeof view[i]);
            memcpy(plane(i), box, sizeof box);
        }
        float& average = *reinterpret_cast<float*>(lr + 0x418); // smoothed over the chunks a search adds
        int& dirty = *reinterpret_cast<int*>(culler + 0xC);     // chunks waiting for a rebuild (+0x10: last frame's)
        const float averageBefore = average;
        const int dirtyBefore = dirty;
        // The idle mesh builders (50, taken from the end of a vector): most of them stay for the chunks in view.
        uintptr_t*& builders = *reinterpret_cast<uintptr_t**>(culler + 0x870);
        uintptr_t* const all = builders;
        const ptrdiff_t idle = *reinterpret_cast<uintptr_t**>(culler + 0x878) - all;
        builders += std::min<ptrdiff_t>(idle, *reinterpret_cast<int*>(culler + 0x10) > 0 ? 42 : 20);
        oFlood(culler, camera, a3, a4);
        builders = all;
        average = averageBefore, dirty = dirtyBefore;
        for (int i = 0; i < 5; ++i) memcpy(plane(i), view[i], sizeof view[i]);
    }

    void __fastcall hkFlood(uintptr_t culler, float* camera, uint8_t a3, uint8_t a4)
    {
        const float reach = s_shadowCull.load(std::memory_order_relaxed) ? PackRuntime::ShadowReach() : 0.f;
        const uintptr_t lr = *reinterpret_cast<uintptr_t*>(culler + 0x9D0);
        if (reach <= 0.f || !lr || *reinterpret_cast<uint8_t*>(culler + 0x19)) // the camera already has a second frustum
            return oFlood(culler, camera, a3, a4);
        FindCasters(culler, lr, camera, a3, a4, reach);
        ChunkList* lists = reinterpret_cast<ChunkList*>(lr + 0x10);
        ptrdiff_t casters[kLayers];
        for (int i = 0; i < kLayers; ++i) casters[i] = lists[i].end - lists[i].begin;
        oFlood(culler, camera, a3, a4);

        const SearchGrid& grid = **reinterpret_cast<SearchGrid**>(culler + 0x838);
        const uint8_t search = *reinterpret_cast<uint8_t*>(culler + 0x868);
        static uint64_t s_last = 0;
        static unsigned s_turn = 0;
        const bool all = ChunkCapture::Frame() - s_last > 8; // the first time: none of them is known yet
        s_last = ChunkCapture::Frame(), ++s_turn;
        static std::vector<uintptr_t> s_extra;
        for (int i = 0; i < kLayers; ++i)
        {
            if (!casters[i]) continue;
            ChunkList& l = lists[i];
            s_extra.clear();
            for (ptrdiff_t k = 0; k < casters[i]; ++k)
            {
                const ChunkAt at(l.begin[k]);
                if (!all && unsigned(at.x + at.y * 3 + at.z * 5) % 8 != s_turn % 8) continue;
                const uint8_t* cell = grid.begin[((grid.mask & at.z) << grid.shiftZ) + (at.y << grid.shiftY) + (grid.mask & at.x)];
                if (cell[7] != search || !(cell[6] & 2)) s_extra.push_back(l.begin[k]);
            }
            l.end = std::copy(l.begin + casters[i], l.end, l.begin);
            l.end = std::copy(s_extra.begin(), s_extra.end(), l.end);
        }
    }

    // Draws the chunks of one terrain layer (list +0, layer +8).
    using LayerFn = void(__fastcall*)(uintptr_t lr, void* a2, uintptr_t list);
    LayerFn oDrawLayer = nullptr;
    void __fastcall hkDrawLayer(uintptr_t lr, void* a2, uintptr_t list)
    {
        ChunkCapture::SetLayer(*reinterpret_cast<int*>(list + 8));
        oDrawLayer(lr, a2, list);
        ChunkCapture::SetLayer(-1);
    }
}

// Java-like sky light in water. Bedrock 1.1.5 water takes ~3 sky light levels per block (the sea floor 4 blocks
// down: level 3), modern Java's 1 (level 11), and Complementary lights everything under water from that value, so
// the floor was near black. BlockSource::getBrightnessPair 0x140B73890 (region, out {sky, block}, BlockPos*,
// Brightness* minBlock) is what the chunk tessellator's light cache (0x1405374B0) and the entity / weather
// renderers read (no game logic calls it; that uses 0x140B73A10 / getRawBrightness 0x140B73B70). While a pack
// draws, a water block's sky light becomes (sky light above the water column) - (blocks down from the surface).
// BlockSource::getBlockID 0x140B73250 (region, out byte, pos); ids 8 flowing water, 9 water. The meshes are
// rebuilt when this turns on or off.
namespace
{
    std::atomic<bool> s_fullSkyLight = false;
    using PairFn = uint8_t*(__fastcall*)(uintptr_t region, uint8_t* out, const int* pos, const uint8_t* minBlock);
    using BlockIdFn = uint8_t*(__fastcall*)(uintptr_t region, uint8_t* out, const int* pos);
    PairFn oBrightnessPair = nullptr;
    BlockIdFn s_blockId = nullptr;

    bool IsWater(uintptr_t region, const int* pos)
    {
        uint8_t id = 0;
        s_blockId(region, &id, pos);
        return id == 8 || id == 9;
    }

    uint8_t* __fastcall hkBrightnessPair(uintptr_t region, uint8_t* out, const int* pos, const uint8_t* minBlock);

    // Light at the camera block (Iris eyeBrightness): the player's BlockSource (+0xD8), eye +0x88; water
    // follows the Java-like water light while a pack draws. Render thread, like the biome lookup.
    bool EyeLight(float out[2])
    {
        const uintptr_t player = Game::LocalPlayer();
        uintptr_t region = 0;
        float eye[3];
        if (!oBrightnessPair || !player || !Game::Read(player + 0xD8, region) || !region || !Game::Read(player + 0x88, eye)) return false;
        const int pos[3] = {(int)std::floor(eye[0]), (int)std::floor(eye[1]), (int)std::floor(eye[2])};
        uint8_t pair[2] = {15, 0}, none = 0;
        hkBrightnessPair(region, pair, pos, &none);
        out[0] = pair[1], out[1] = pair[0];
        return true;
    }

    uint8_t* __fastcall hkBrightnessPair(uintptr_t region, uint8_t* out, const int* pos, const uint8_t* minBlock)
    {
        uint8_t* r = oBrightnessPair(region, out, pos, minBlock);
        if (!s_fullSkyLight.load(std::memory_order_relaxed) || !s_blockId || r[0] >= 14 || !IsWater(region, pos)) return r;
        int above[3] = {pos[0], pos[1], pos[2]};
        // (sky above) - depth can't beat the current value once depth >= 15 - current: stop there (deep water).
        for (int depth = 1; 15 - depth > int(r[0]); ++depth)
        {
            ++above[1];
            if (IsWater(region, above)) continue;
            uint8_t top[2] = {0, 0}, none = 0;
            oBrightnessPair(region, top, above, &none);
            const int java = int(top[0]) - depth;
            if (java > int(r[0])) r[0] = uint8_t(java);
            break;
        }
        return r;
    }
}

Module* CreateShaders()
{
    auto* m = new Shaders();
    Shaders::s_instance = m;
    ModuleUtil::Hook(Modules::FindPattern("48 8B C4 55 57 41 56 48 8B EC 48 83 EC 60 48 C7 45 C0 FE FF FF FF 48 89 58 10 48 89 70 20 48 8B 05 ?? ?? ?? ?? 48 33 C4"),
                     &hkCull, reinterpret_cast<void**>(&oCull), "render chunk culler");
    ModuleUtil::Hook(Modules::FindPattern("48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 54 41 55 41 56 41 57 48 8D A8 28 FF FF FF "
                                          "48 81 EC B0 01 00 00 44 0F 29 50 88 44 0F 29 A0 68"),
                     &hkFlood, reinterpret_cast<void**>(&oFlood), "render chunk flood fill");
    ModuleUtil::Hook(Modules::FindPattern("48 89 5C 24 08 48 89 6C 24 20 56 57 41 55 41 56 41 57 48 83 EC 20 49 8B 18 49 8B F0"),
                     &hkDrawLayer, reinterpret_cast<void**>(&oDrawLayer), "chunk layer drawing");
    s_blockId = reinterpret_cast<BlockIdFn>(Modules::FindPattern(
        "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 49 8B F0 41 8B 48 04 48 8B FA 85 C9 0F 88"));
    if (s_blockId)
        ModuleUtil::Hook(Modules::FindPattern("48 89 5C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 30 0F B6 41 60 48 8B D9 88 02 4D 8B F9 0F B6 41 61"),
                         &hkBrightnessPair, reinterpret_cast<void**>(&oBrightnessPair), "BlockSource::getBrightnessPair");
    else Log("shaders: BlockSource::getBlockID not found (water light stays vanilla)");
    return m;
}

void Shaders::SetFullSkyLight(bool on)
{
    static bool s_pending = false;
    if (s_fullSkyLight.exchange(on) != on)
        Log("shaders: Java water light %s", on ? "on" : "off"), s_pending = oBrightnessPair != nullptr;
    if (s_pending && Packs::RebuildChunks()) s_pending = false, Log("shaders: rebuilding the chunk meshes for the water light");
}

void ShadersDebugOption(const char* text)
{
    if (Shaders::s_instance) Shaders::s_instance->DebugOption(text);
}
void ShadersDebugScreen(const char* name)
{
    if (Shaders::s_instance) Shaders::s_instance->DebugScreen(name);
}
void ShadersDebugSelectPack(const char* name)
{
    if (Shaders::s_instance) Shaders::s_instance->DebugSelect(name), Log("shaders: selecting pack %s", name);
}

void ShadersDebugHeld(const char* spec)
{
    const char* eq = strchr(spec, '=');
    const size_t n = eq ? (size_t)(eq - spec) : strlen(spec);
    strncpy_s(g_heldOverride, spec, std::min(n, sizeof g_heldOverride - 1));
    g_heldOverrideLight = eq ? atoi(eq + 1) : 0;
    Log("shaders: held override \"%s\" light %d", g_heldOverride, g_heldOverrideLight);
}

void ShadersDebugShadowCull(bool on)
{
    s_shadowCull = on;
    Log("shaders: shadow chunk culling %s", on ? "on" : "off");
}

void ShadersDebugInstall()
{
    if (Shaders::s_instance) Shaders::s_instance->DebugInstall();
}

// Dev: clawz.page "biome" logs the Biome object under the player (field research).
void ShadersDebugBiome()
{
    const uintptr_t b = BiomeAtPlayer();
    Log("biome: %p, render time %d", reinterpret_cast<void*>(b), g_renderWorldTime.load());
    if (!b) return;
    const uintptr_t table = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + 0x190C450; // Biome* [256] by id (0x14190c450)
    for (int i = 0; i < 256; ++i)
    {
        uintptr_t e = 0;
        if (Game::Read(table + i * 8, e) && e == b) Log("biome: table index %d", i);
    }
    for (int off = 0; off < 0x140; off += 0x10)
    {
        uint32_t d[4] = {};
        Game::Read(reinterpret_cast<const void*>(b + off), d, sizeof d);
        float f[4];
        memcpy(f, d, sizeof f);
        Log("biome +%03X: %08X %08X %08X %08X | %g %g %g %g", off, d[0], d[1], d[2], d[3], f[0], f[1], f[2], f[3]);
    }
    for (int off = 0; off < 0x140; off += 8) // MSVC std::string: size +0x10, capacity +0x18
    {
        uint64_t size = 0, cap = 0;
        if (!Game::Read(b + off + 0x10, size) || !Game::Read(b + off + 0x18, cap) || size == 0 || size > 64 || cap < size || cap > 4096) continue;
        char text[65] = {};
        uintptr_t ptr = b + off;
        if (cap >= 16) Game::Read(b + off, ptr);
        if (Game::Read(reinterpret_cast<const void*>(ptr), text, (size_t)size)) Log("biome string +%03X: \"%s\"", off, text);
    }
}
