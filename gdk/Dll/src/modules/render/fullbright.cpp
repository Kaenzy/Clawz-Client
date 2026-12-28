// Fullbright: the world is lit as with an endless Night Vision effect, for rendering only. In 1.26 the
// renderer asks the camera entity for Night Vision (effect id 16) in a few places: the shader lighting
// constants, the fog color and the lightmap builders, all as `mov edx, 16; call getEffect`. Those call
// sites are found at load; while the module is on, getEffect hands them a fake infinite effect. Gameplay
// code never sees it. "Brightness": the light map builder gets that effect's strength in its BaseLightData (+0x28), turned
// down for the call; the fog is only brightened from half strength on (it has no strength of its own to change). (Raising gamma, as older clients do, barely changes anything in 1.26.)
#include "common.h"
#include "sigs.h"
#include <intrin.h>

namespace
{
    using namespace ModuleUtil;

    constexpr int kNightVision = 16;
    constexpr int kPulseDuration = 193; // ticks left at which the pulse gives 0.985
    // LevelRendererPlayer::setupFog, where two of the queries are.
    constexpr uintptr_t kFogFirst = Off::kSetupFogFirst, kFogLast = Off::kSetupFogLast;
    std::atomic<bool> s_on = false;
    std::atomic<float> s_strength = 1.f;
    std::vector<uintptr_t> s_renderSites; // return addresses of the renderer's Night Vision queries
    struct alignas(16) FakeEffect
    {
        int id = kNightVision;
        std::atomic<int> duration = -1; // -1 = infinite: full strength, no flicker
        uint8_t rest[0x78] = {};
    } s_fake;

    using GetEffectFn = void*(__fastcall*)(void* entity, int id);
    GetEffectFn oGetEffect;
    void* __fastcall hkGetEffect(void* entity, int id)
    {
        if (id == kNightVision && s_on)
        {
            const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress()), rva = ret - Game::Base();
            if (s_strength < 0.5f && rva >= kFogFirst && rva < kFogLast) return oGetEffect(entity, id);
            for (uintptr_t site : s_renderSites)
                if (site == ret) return &s_fake;
        }
        return oGetEffect(entity, id);
    }

    // The strength, for the length of a light map build.
    class Dimmed
    {
    public:
        explicit Dimmed(void* data) : at(reinterpret_cast<uintptr_t>(data) + 0x28)
        {
            const float strength = s_strength;
            if (s_on && strength < 1.f && Game::Read(at, before)) changed = Game::Write(at, before * strength);
        }
        ~Dimmed()
        {
            if (changed) Game::Write(at, before);
        }

    private:
        uintptr_t at;
        float before = 0.f;
        bool changed = false;
    };
    using BuildImageFn = bool(__fastcall*)(void* self, void* data, void* image, unsigned a, float b, float c, bool d);
    BuildImageFn oBuildImage;
    bool __fastcall hkBuildImage(void* self, void* data, void* image, unsigned a, float b, float c, bool d)
    {
        const Dimmed dimmed(data);
        return oBuildImage(self, data, image, a, b, c, d);
    }
    using BuildSplitFn = bool(__fastcall*)(void* self, void* data, void* image, unsigned a, float b, bool c);
    BuildSplitFn oBuildSplit;
    bool __fastcall hkBuildSplit(void* self, void* data, void* image, unsigned a, float b, bool c)
    {
        const Dimmed dimmed(data);
        return oBuildSplit(self, data, image, a, b, c);
    }

    class Fullbright : public Module
    {
    public:
        Fullbright() : Module("Fullbright", "See everything clearly, even in the dark", Category::Render)
        {
            settings.push_back(Setting::MakeSlider("Brightness", 100.f, 10.f, 100.f, "%.0f%%"));
        }
        void OnFrame() override
        {
            // The game builds the light map again only when its light data changed, and our strength comes after that comparison.
            // An effect that is about to end pulses (0.7 + 0.3 * sin): for a few frames one that is at its brightest there.
            const float strength = settings[0].value / 100.f;
            if (strength != s_strength.exchange(strength)) m_refresh = 4;
            s_fake.duration = m_refresh > 0 ? kPulseDuration : -1;
            if (m_refresh > 0) --m_refresh;
        }
        void OnEnable() override { s_on = true; }
        void OnDisable() override { s_on = false; }

    private:
        int m_refresh = 0;
    };
}

Module* CreateFullbright()
{
    auto* m = new Fullbright();
    uint8_t* getEffect = Sigs::Resolve(Sigs::ActorGetEffect);
    if (getEffect)
        for (uint8_t* site : Game::FindAll("BA 10 00 00 00 E8"))
            if (Game::Rel32(site + 6) == getEffect) s_renderSites.push_back(reinterpret_cast<uintptr_t>(site + 10));
    Log("fullbright: %zu night vision queries", s_renderSites.size());
    m->available = !s_renderSites.empty() && Hook(getEffect, &hkGetEffect, reinterpret_cast<void**>(&oGetEffect), "Actor::getEffect");
    Hook(Sigs::Resolve(Sigs::LightBuildImage), &hkBuildImage, reinterpret_cast<void**>(&oBuildImage), "BaseLightTextureImageBuilder::buildImage");
    Hook(Sigs::Resolve(Sigs::LightBuildImageSplit), &hkBuildSplit, reinterpret_cast<void**>(&oBuildSplit), "BaseLightTextureImageBuilder::buildImageSplit");
    return m;
}
