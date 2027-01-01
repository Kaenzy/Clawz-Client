// Settings -> HUD Visibility: the places for the whole HUD, then a list of the elements that can differ from it.
#include "ui.h"
#include "hudvisibility.h"

namespace Ui
{
    namespace
    {
        float s_visibilityT = 0.f;
        const Module* s_seen = nullptr; // the unfolded element that was already scrolled to

        void ElementRow(Module& m, Setting* own, float width)
        {
            ImGui::PushID(m.name);
            bool custom = false;
            for (int i = 0; i < HudVisibility::kPlaces; ++i) custom |= own[i].choice != 0;
            float& hover = *ImGui::GetStateStorage()->GetFloatRef(ImGui::GetID("##hover"), 0.f);
            const bool open = s_visibilityModule == &m;
            const Row r = BeginRow("##element", width, hover, 22.f);
            const float th = TextSize(s_fontMedium, 12.5f, "Ag").y;
            const char* state = custom ? "Custom" : "Same as above";
            const ImVec2 ss = TextSize(s_fontRegular, 12.f, state);
            IconText(r.dl, {r.p.x + 8.f, r.mid}, m.icon, 13.f, Fade(m.enabled ? A1() : kT3));
            TextEllipsis(r.dl, s_fontMedium, 12.5f, {r.p.x + 26.f, std::round(r.mid - th * 0.5f)}, Fade(m.enabled ? kT1 : kT3), m.name, width - ss.x - 70.f);
            r.dl->AddText(s_fontRegular, 12.f, {r.q.x - 24.f - ss.x, std::round(r.mid - ss.y * 0.5f)}, Fade(custom ? A1() : kT3), state);
            IconText(r.dl, {r.q.x - 8.f, r.mid}, open ? 0xE70E : 0xE70D /* chevrons */, 9.f, Fade(Mix(kT3, kT1, hover)));
            if (r.clicked) s_visibilityModule = open ? nullptr : &m, s_seen = nullptr;
            if (open)
            {
                for (int i = 0; i < HudVisibility::kPlaces; ++i)
                {
                    const int hit = ChoiceInline(own[i].name, HudVisibility::ForPlace(i).name, own[i].choices, own[i].choice, 26.f, width, 244.f);
                    if (hit >= 0) own[i].choice = hit;
                }
                // Just unfolded near the end of the list: scrolled until all of it shows.
                if (s_seen != &m && ImGui::GetCursorScreenPos().y > ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - 12.f) ImGui::SetScrollHereY(1.f);
                s_seen = &m;
            }
            ImGui::PopID();
        }
    }

    void HudVisibilityWindow(ImVec2 panelPos, ImVec2 panelSize, float alpha)
    {
        ImRect area;
        const bool hidden = HudVisibility::hidden;
        if (!BeginOverlay("##clawzvisibility", "HUD Visibility", hidden ? "Your HUD is hidden right now. Press the hide key again to show it." : "Choose where your HUD shows up.",
                          s_visibilityOpen, s_visibilityT, panelPos, panelSize, alpha, area)) return;
        const float cw = BeginOverlayList(area), inner = cw - 28.f;

        SectionLabel("WHOLE HUD");
        BeginGroup(cw);
        bool faded = false;
        for (int i = 0; i < HudVisibility::kPlaces; ++i)
        {
            Setting& s = HudVisibility::ForPlace(i);
            const int hit = ChoiceInline(s.name, s.name, s.choices, s.choice, 0.f, inner, 204.f);
            if (hit >= 0) s.choice = hit;
            faded |= s.choice == HudVisibility::kFaded;
        }
        for (Module* m : Modules::All())
            if (const Setting* own = HudVisibility::Exceptions(*m))
                for (int i = 0; i < HudVisibility::kPlaces; ++i) faded |= own[i].choice == HudVisibility::kFaded + 1;
        if (faded) SliderRow(HudVisibility::FadedOpacity(), inner);
        Setting& key = HudVisibility::HideKey();
        KeyRow("##hidehud", key.name, "Hides your whole HUD until you press it again", key.key, key.hover, inner, KeyConflictText(&key.key, key.key));
        EndGroup();

        SectionLabel("SINGLE MODULES");
        BeginGroup(cw);
        for (const bool on : {true, false}) // the ones in use first
            for (Module* m : Modules::All())
                if (Setting* own = m->enabled == on ? HudVisibility::Exceptions(*m) : nullptr) ElementRow(*m, own, inner);
        EndGroup();
        if (WideButton("##resetvisibility", "Reset to default", 0xE777 /* reset */, cw, A1(), A2(), false)) HudVisibility::Settings().ResetSettings();
        EndOverlayList();
        EndOverlay();
    }
}
