// See hudvisibility.h.
#include "hudvisibility.h"
#include "common.h"
#include "uitree.h"
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>

namespace
{
    using namespace HudVisibility;
    constexpr const char* kPlaceNames[kPlaces] = {"Chat", "Inventory and chests", "Pause menu and other screens", "Main menu"};
    enum { kFadedOpacity = kPlaces, kHideKey, kFirstException };

    // These decide themselves when they show: the game's own chat, and a list that is only there while its key is held.
    bool HasOwnRules(const Module& m) { return !strcmp(m.name, "Game Chat") || !strcmp(m.name, "Tab List"); }

    class HudVisibilityModule : public Module
    {
    public:
        explicit HudVisibilityModule(const std::vector<Module*>& all) : Module("HUD Visibility", "Where your HUD shows up", Category::Hud)
        {
            internal = enabled = true;
            listed = false;
            for (int p = 0; p < kPlaces; ++p) settings.push_back(Setting::MakeChoice(kPlaceNames[p], p == kChat ? kShow : kHide, {"Show", "Faded", "Hide"}));
            settings.push_back(Setting::MakeSlider("Faded opacity", 40.f, 10.f, 90.f, "%.0f%%"));
            settings.push_back(Setting::MakeKey("Hide HUD key", 0));
            for (const Module* m : all)
            {
                if (!m->hud || HasOwnRules(*m)) continue;
                m_first[m] = static_cast<int>(settings.size());
                const bool watermark = !strcmp(m->name, "Watermark"); // always there, except where the chat's switch says no
                for (int p = 0; p < kPlaces; ++p)
                {
                    m_names.push_back(std::string(m->name) + ": " + kPlaceNames[p]);
                    settings.push_back(Setting::MakeChoice(m_names.back().c_str(), watermark && p != kChat ? kShow + 1 : 0, {"Same", "Show", "Faded", "Hide"}));
                }
            }
        }
        void OnKey(int vk) override
        {
            if (vk && vk == settings[kHideKey].key) hidden = !hidden;
        }
        void OnFrame() override
        {
            if (!settings[kHideKey].key) hidden = false; // no key left that brings it back
            if (pretend >= 0) m_place = pretend;
#ifndef CLAWZ_HOST // the test host has no player
            else if (!Game::LocalPlayer()) m_place = kMainMenu; // its newer pages (Play) are no ScreenViews
#endif
            else if (UiTree::GameScreenOpen()) m_place = UiTree::ContainerOpen() ? kInventory : kScreens;
            else m_place = UiTree::ChatOpen() ? kChat : kPlaying;
        }
        Setting* First(const Module& m)
        {
            const auto it = m_first.find(&m);
            return it == m_first.end() ? nullptr : &settings[it->second];
        }
        float AlphaOf(const Module& m)
        {
            if (hidden) return 0.f;
            if (m_place == kPlaying) return 1.f;
            const Setting* own = First(m);
            if (!own) return m_place == kChat ? 1.f : 0.f;
            const int look = own[m_place].choice ? own[m_place].choice - 1 : settings[m_place].choice;
            return look == kShow ? 1.f : look == kFaded ? settings[kFadedOpacity].value / 100.f : 0.f;
        }

    private:
        std::deque<std::string> m_names; // the settings point into it
        std::unordered_map<const Module*, int> m_first;
        int m_place = kPlaying;
    };
    HudVisibilityModule* s_module = nullptr;
}

namespace HudVisibility
{
    Module* Create(const std::vector<Module*>& all) { return s_module = new HudVisibilityModule(all); }
    float Alpha(const Module& m) { return s_module->AlphaOf(m); }
    Module& Settings() { return *s_module; }
    Setting& ForPlace(int place) { return s_module->settings[place]; }
    Setting& FadedOpacity() { return s_module->settings[kFadedOpacity]; }
    Setting& HideKey() { return s_module->settings[kHideKey]; }
    Setting* Exceptions(const Module& m) { return s_module->First(m); }
}
