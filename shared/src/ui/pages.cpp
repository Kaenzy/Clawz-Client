// Page contents: a module's settings (the inspector) and the client Settings tab.
#include "ui.h"
#include "version.h"
#if CLAWZ_GRAPHICS_API
#include "graphicsapi.h"
#endif

namespace Ui
{
    void ModuleSettings(Module& m, float width)
    {
        if (s_pickerModule != &m) s_picker = nullptr; // a picker never stays open across modules
        if (m.SettingsPageFirst())
        {
            m.OnSettingsPage(width);
            if (!m.settings.empty()) ImGui::Dummy({0, 2});
        }
        const char* currentGroup = nullptr;
        // Shown: the module allows it and its parent chain is active (a dependent setting shows only
        // while its parent toggle is on / choice matches, and the parent itself is shown).
        auto visible = [&](size_t index) {
            for (int i = static_cast<int>(index), depth = 0; i >= 0 && i < static_cast<int>(m.settings.size()) && depth < 8; ++depth)
            {
                const Setting& s = m.settings[i];
                if (!m.SettingVisible(i)) return false;
                if (s.parent < 0 || s.parent >= static_cast<int>(m.settings.size())) return true;
                const Setting& par = m.settings[s.parent];
                if (!(par.type == Setting::Type::Choice ? (par.choice == s.parentChoice) != s.parentNot : par.on)) return false;
                i = s.parent;
            }
            return true;
        };
        for (size_t i = 0; i < m.settings.size(); ++i)
        {
            Setting& s = m.settings[i];
            if (!visible(i)) continue;
            if (s.group && (!currentGroup || strcmp(s.group, currentGroup) != 0))
            {
                SectionLabel(s.group);
                currentGroup = s.group;
            }
            // Consecutive sliders of the same group share one card.
            if (s.group && s.type == Setting::Type::Slider && s.parent < 0)
            {
                Setting* items[16];
                int count = 0;
                size_t last = i;
                for (; i < m.settings.size() && count < 16 && m.settings[i].type == Setting::Type::Slider && m.settings[i].group &&
                       !strcmp(m.settings[i].group, s.group) && m.settings[i].parent < 0;
                     ++i)
                    if (visible(i)) items[count++] = &m.settings[i], last = i;
                i = last;
                SliderGroupCard(items, count, width);
                m.AfterSetting(static_cast<int>(i), width);
                continue;
            }
            float w = width;
            if (s.parent >= 0 && s.parent < static_cast<int>(m.settings.size()))
            {
                // Dependent setting: indented under its parent.
                const float indent = 12.f;
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 2.f); // sit closer to the parent
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
                w = width - indent;
            }
            switch (s.type)
            {
            case Setting::Type::Toggle:
                if (SwitchRow(s.name, s.Title(), s.Description(), s.on, s.anim, s.hover, w) && FlipAllowed(&s.on)) s.on = !s.on;
                break;
            case Setting::Type::Slider: SliderRow(s, w); break;
            case Setting::Type::Choice: ChoiceRow(s, w); break;
            case Setting::Type::Color: ColorRow(s, w); break;
            case Setting::Type::Key: KeyRow(s.name, s.Title(), s.Description(), s.key, s.hover, w, KeyConflictText(&s.key, s.key)); break;
            }
            m.AfterSetting(static_cast<int>(i), width);
        }
        if (!m.SettingsPageFirst()) m.OnSettingsPage(width);
    }

    void SettingsPage(float width)
    {
        // Two columns on a wide page: interface + theme | menu key + client.
        const bool two = width >= 640.f;
        const float gap = 16.f, colW = two ? std::floor((width - gap) * 0.5f) : width, inner = colW - 28.f;
        const ImVec2 origin = ImGui::GetCursorScreenPos();

        SectionLabel("INTERFACE");
        BeginGroup(colW);
        SettingRow(2, "Background blur", "Blur the game behind the menu", s_backdropBlur, inner);
        SettingRow(3, "Background particles", "Drifting particle network behind the menu", s_showParticles, inner);
        SettingRow(4, "Notifications", "Pop-up when a module is turned on or off", s_showToasts, inner);
        {
            static const std::vector<const char*> layouts = {"Side panel", "Classic"}, sizes = {"Small", "Default", "Large"};
            const int l = ChoiceLine("##layout", "Module settings", s_settingsLayout == 0 ? "Next to the module list, always visible" : "Opens in place of the module list, preview beside the menu",
                                     layouts, s_settingsLayout, inner);
            if (l >= 0 && l != s_settingsLayout) s_settingsLayout = l, s_moduleWindow = false;
            const int z = ChoiceLine("##menusize", "Menu size", nullptr, sizes, s_menuSize, inner);
            if (z >= 0) s_menuSize = z;
        }
#if CLAWZ_HUD_PLACES
        const float half = std::floor((inner - 8.f) * 0.5f);
        if (WideButton("##edithud2", "Edit HUD layout", 0xE7F8 /* screen */, half, A1(), A2(), false)) s_hudEdit = true;
        ImGui::SameLine(0, inner - half * 2.f);
        if (WideButton("##hudvisibility", "HUD Visibility", 0xE890 /* eye */, half, A1(), A2(), false)) s_visibilityOpen = true;
#else
        if (WideButton("##edithud2", "Edit HUD layout", 0xE7F8 /* screen */, inner, A1(), A2(), false)) s_hudEdit = true;
#endif
        EndGroup();

        SectionLabel("THEME");
        BeginGroup(colW);
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const int n = IM_ARRAYSIZE(kAccents), perRow = 4;
            const float g = 8.f, sw = std::floor((inner - g * (perRow - 1)) / perRow), sh = 40.f;
            for (int i = 0; i < n; ++i)
            {
                if (i % perRow) ImGui::SameLine(0, g);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::PushID(100 + i);
                if (ImGui::InvisibleButton("##theme", {sw, sh})) s_accentIdx = i;
                const bool hovered = ImGui::IsItemHovered();
                ImGui::PopID();
                const ImVec2 q = {p.x + sw, p.y + sh};
                const bool selected = s_accentIdx == i;
                dl->AddRectFilled(p, q, Fade(selected ? kS3 : hovered ? kS3 : kBg0), 9.f);
                dl->AddRect(p, q, Fade(selected ? WithAlpha(kAccents[i].a, 0.6f) : hovered ? kLine2 : kLine), 9.f);
                const ImVec2 c = {p.x + 16.f, p.y + sh * 0.5f};
                if (selected) dl->AddCircleFilled(c, 10.f, Fade(WithAlpha(kAccents[i].a, 0.18f)), 32);
                dl->AddCircleFilled(c, 6.f, Fade(kAccents[i].a), 32);
                const ImVec2 ts = TextSize(s_fontMedium, 12.f, kAccents[i].name);
                dl->AddText(s_fontMedium, 12.f, {p.x + 29.f, std::round(p.y + (sh - ts.y) * 0.5f)}, Fade(selected ? kT1 : kT2), kAccents[i].name);
            }
        }
        EndGroup();
        const float leftBottom = ImGui::GetCursorScreenPos().y;

        if (two) ImGui::SetCursorScreenPos({origin.x + colW + gap, origin.y});
        ImGui::BeginGroup();
        SectionLabel("MENU KEY");
        BeginGroup(colW);
        {
            char name[64];
            const bool capturing = State::bindingKey && !s_bindTarget;
            if (capturing) snprintf(name, sizeof name, "Press any key\xE2\x80\xA6   (Esc cancels)");
            else KeyName(State::menuKey, name, sizeof name);
            if (WideButton("##bind", name, 0xE765 /* keyboard */, inner, A1(), A2(), capturing) && !State::bindingKey)
            {
                s_bindTarget = nullptr; // menu key
                State::bindingKey = true;
            }
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const char* conflict = KeyConflictText(nullptr, State::menuKey);
            dl->AddText(s_fontRegular, 11.5f, p, Fade(conflict ? kAmber : kT3), conflict ? conflict : "Opens and closes the menu. Esc also closes it.");
            ImGui::Dummy({inner, 14.f});
            if (WideButton("##keybinds", "All keybinds", 0xE765 /* keyboard */, inner, A1(), A2(), false)) s_keybindsOpen = true;
        }
        EndGroup();

        SectionLabel("CLIENT");
        BeginGroup(colW);
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            dl->AddText(s_fontSemi, 13.f, p, Fade(kT1), CLIENT_NAME " v" CLAWZ_VERSION);
            dl->AddText(s_fontRegular, 11.5f, {p.x, p.y + 18.f}, Fade(kT3), "Minecraft Bedrock " CLIENT_VERSION);
            ImGui::Dummy({inner, 32.f});
#if CLAWZ_GRAPHICS_API
            {
                static const std::vector<const char*> versions = {"Default", "DirectX 11", "DirectX 12"};
                const int next = GraphicsApi::Next(), shown = next ? next - 10 : 0;
                const int hit = ChoiceLine("##directx", "DirectX version", GraphicsApi::on11 ? "Now on 11. Changes when the launcher starts the game" : "Now on 12. Changes when the launcher starts the game",
                                           versions, shown, inner);
                if (hit >= 0 && hit != shown) GraphicsApi::SetNext(hit ? hit + 10 : 0);
            }
#endif
            if (WideButton("##unload", "Unload client", kIconPower, inner, kDanger, kDanger, true)) g_unload = true;
        }
        EndGroup();
        ImGui::EndGroup();
        if (two && ImGui::GetCursorScreenPos().y < leftBottom)
        {
            ImGui::SetCursorScreenPos({origin.x, leftBottom});
            ImGui::Dummy({0, 0});
        }
        ImGui::Dummy({0, 6});
    }
}
