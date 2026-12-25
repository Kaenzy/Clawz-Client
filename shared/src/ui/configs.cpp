// Settings page: saved configs. Name + save card, one row per config (click = load; save over, rename,
// copy to clipboard, delete), an undo card after a load and import from the clipboard.
#include "ui.h"
#include "config.h"
#include "theme.h"
#include <windows.h>
#include <cstring>

namespace Ui
{
    namespace
    {
        constexpr unsigned kIconSave = 0xE74E, kIconRename = 0xE8AC, kIconCopy = 0xE8C8, kIconDelete = 0xE74D, kIconConfirm = 0xE73E,
                           kIconPaste = 0xE77F, kIconLoad = 0xE896;
        char s_newName[32] = "";
        char s_renameBuf[32] = "";
        std::string s_renaming, s_confirmDelete, s_loaded;
        double s_confirmAt = 0.0, s_loadedAt = 0.0;
        bool s_focusRename = false;
        float s_rowHover[64] = {}, s_nameFocus = 0.f, s_renameFocus = 0.f;

        int NameFilter(ImGuiInputTextCallbackData* data)
        {
            const ImWchar c = data->EventChar;
            return c < 128 && (isalnum(c) || strchr(" _-.()", static_cast<char>(c))) ? 0 : 1;
        }

        std::string Trimmed(const char* s)
        {
            std::string t = s;
            while (!t.empty() && t.back() == ' ') t.pop_back();
            while (!t.empty() && t.front() == ' ') t.erase(0, 1);
            return t;
        }

        bool Exists(const std::string& name)
        {
            for (const Config::Profile& p : Config::Profiles())
                if (!_stricmp(p.name.c_str(), name.c_str())) return true;
            return false;
        }

        void When(unsigned long long ft, char* out, size_t len)
        {
            FILETIME utc{static_cast<DWORD>(ft), static_cast<DWORD>(ft >> 32)}, local;
            SYSTEMTIME st{}, now{};
            FileTimeToLocalFileTime(&utc, &local);
            FileTimeToSystemTime(&local, &st);
            GetLocalTime(&now);
            static const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
            if (st.wYear == now.wYear && st.wMonth == now.wMonth && st.wDay == now.wDay) snprintf(out, len, "today %02d:%02d", st.wHour, st.wMinute);
            else snprintf(out, len, "%d %s %02d:%02d", st.wDay, kMonths[(st.wMonth + 11) % 12], st.wHour, st.wMinute);
        }

        // Card with a text field and up to two pill buttons on the right. Returns 1 / 2 = button (or
        // Enter = 1), 0 = nothing.
        int InputCard(const char* id, char* buf, size_t size, const char* hint, const char* primary, const char* secondary, float& focus,
                      bool focusNow, float width)
        {
            static float hover = 0.f;
            Row r = BeginRow(id, width, hover, 60.f, false);
            const ImVec2 after = ImGui::GetCursorScreenPos();
            const float pw = std::max(TextSize(s_fontSemi, 15.f, primary).x + 32.f, 84.f);
            const float sw = secondary ? std::max(TextSize(s_fontSemi, 15.f, secondary).x + 28.f, 76.f) : 0.f;
            // Flush with the cards below (the row has no card of its own); pills (28 px) centred on the field.
            const float px = r.q.x - pw, sx = px - 8.f - sw, by = r.mid - 14.f;
            const ImVec2 fp = {r.p.x, r.mid - 18.f}, fq = {(secondary ? sx : px) - 8.f, r.mid + 18.f};
            r.dl->AddRectFilled(fp, fq, Fade(kPanel), 9.f);
            r.dl->AddRect(fp, fq, Fade(Mix(kLine, A1(0.8f), focus)), 9.f, 0, 1.f + focus * 0.5f);

            int result = 0;
            ImGui::PushID(id);
            ImGui::SetCursorScreenPos({fp.x + 12.f, std::round(r.mid - (ImGui::GetFontSize() + 8.f) * 0.5f)}); // 8 = FramePadding.y * 2
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, A1(0.35f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, 4});
            ImGui::SetNextItemWidth(fq.x - fp.x - 24.f);
            if (focusNow) ImGui::SetKeyboardFocusHere();
            if (ImGui::InputTextWithHint("##field", hint, buf, size, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCharFilter,
                                         NameFilter))
                result = 1;
            focus = Approach(focus, ImGui::IsItemActive() ? 1.f : 0.f, 8.f);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);
            if (PillButton("##primary", primary, {px, by}, pw, true)) result = 1;
            if (secondary && PillButton("##secondary", secondary, {sx, by}, sw, false)) result = 2;
            ImGui::PopID();
            ImGui::SetCursorScreenPos(after);
            return result;
        }
    }

    void ConfigsSection(float width)
    {
        const double now = ImGui::GetTime();
        if (!s_confirmDelete.empty() && now - s_confirmAt > 3.0) s_confirmDelete.clear();

        // New config from the current setup.
        const std::string typed = Trimmed(s_newName);
        const bool overwrite = !typed.empty() && Exists(typed);
        if (InputCard("##newconfig", s_newName, sizeof s_newName, "Name your current setup...", overwrite ? "Overwrite" : "Save", nullptr,
                      s_nameFocus, false, width) == 1)
        {
            if (!Config::ValidName(typed)) NotifyInfo("Pick a name", "Letters, numbers, spaces and - _ . ( )", kIconSave, 3.f);
            else if (Config::SaveProfile(typed))
            {
                NotifyInfo(overwrite ? "Config updated" : "Config saved", typed.c_str(), kIconSave, 3.f);
                s_newName[0] = 0;
                s_loaded.clear();
            }
            else NotifyInfo("Couldn't save the config", typed.c_str(), kIconSave, 3.f);
        }

        // Undo right after a load (it replaces every module's settings).
        if (!s_loaded.empty() && Config::CanUndo() && now - s_loadedAt < 15.0)
        {
            const std::string title = "Loaded \"" + s_loaded + "\"";
            switch (Theme::ActionCard("##undo", title.c_str(), "Your previous setup can still be restored", "Undo", "Dismiss", width))
            {
            case 1:
                Config::Undo();
                NotifyInfo("Load undone", "Previous setup restored", kIconLoad, 3.f);
                s_loaded.clear();
                break;
            case 2: s_loaded.clear(); break;
            }
        }

        const std::vector<Config::Profile> profiles = Config::Profiles(); // copy: actions below refresh the list
        const std::string& active = Config::ActiveProfile();
        const bool modified = Config::ActiveModified();
        if (profiles.empty())
        {
            const char* text = "No saved configs yet. Name your setup above and save it.";
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::Dummy({width, 26.f});
            ImGui::GetWindowDrawList()->AddText(s_fontRegular, 14.f, {p.x + 4.f, p.y + 4.f}, Fade(kTextDim), text);
        }
        for (size_t i = 0; i < profiles.size(); ++i)
        {
            const Config::Profile& p = profiles[i];
            ImGui::PushID(p.name.c_str());
            if (s_renaming == p.name)
            {
                const int r = InputCard("##rename", s_renameBuf, sizeof s_renameBuf, "New name", "Rename", "Cancel", s_renameFocus, s_focusRename, width);
                s_focusRename = false;
                if (r == 1)
                {
                    const std::string to = Trimmed(s_renameBuf);
                    if (_stricmp(to.c_str(), p.name.c_str()) && Exists(to)) NotifyInfo("Name already used", to.c_str(), kIconRename, 3.f);
                    else if (!Config::ValidName(to)) NotifyInfo("Pick a name", "Letters, numbers, spaces and - _ . ( )", kIconRename, 3.f);
                    else if (Config::RenameProfile(p.name, to))
                    {
                        if (s_loaded == p.name) s_loaded = to;
                        s_renaming.clear();
                    }
                    else NotifyInfo("Couldn't rename the config", p.name.c_str(), kIconRename, 3.f);
                }
                else if (r == 2 || ImGui::IsKeyPressed(ImGuiKey_Escape)) s_renaming.clear();
                ImGui::PopID();
                continue;
            }

            const bool isActive = p.name == active, confirming = s_confirmDelete == p.name;
            char when[32], desc[128];
            When(p.savedAt, when, sizeof when);
            if (confirming) snprintf(desc, sizeof desc, "Click delete again to remove it");
            else if (isActive) snprintf(desc, sizeof desc, "%s  \xC2\xB7  %d modules on", modified ? "Active, unsaved changes" : "Active", p.modulesOn);
            else snprintf(desc, sizeof desc, "%d modules on  \xC2\xB7  saved %s", p.modulesOn, when);
            const unsigned buttons[] = {kIconSave, kIconRename, kIconCopy, confirming ? kIconConfirm : kIconDelete};
            float& hover = s_rowHover[std::min<size_t>(i, IM_ARRAYSIZE(s_rowHover) - 1)];
            switch (Theme::IconRow("##config", ImTextureID{}, p.name.c_str(), desc, buttons, 4, isActive, hover, width))
            {
            case 0: // load
                if (isActive && !modified) NotifyInfo("Already active", p.name.c_str(), kIconLoad, 2.f);
                else if (Config::LoadProfile(p.name))
                {
                    s_loaded = p.name;
                    s_loadedAt = now;
                    NotifyInfo("Config loaded", p.name.c_str(), kIconLoad, 3.f);
                }
                else NotifyInfo("Couldn't load the config", p.name.c_str(), kIconLoad, 3.f);
                break;
            case 1: // save the current setup over it
                if (Config::SaveProfile(p.name)) NotifyInfo("Config updated", p.name.c_str(), kIconSave, 3.f), s_loaded.clear();
                break;
            case 2:
                s_renaming = p.name;
                snprintf(s_renameBuf, sizeof s_renameBuf, "%s", p.name.c_str());
                s_focusRename = true;
                break;
            case 3:
            {
                const std::string text = Config::Export(p.name);
                if (!text.empty())
                {
                    ImGui::SetClipboardText(text.c_str());
                    NotifyInfo("Copied to clipboard", "Send it to a friend: Import from clipboard", kIconCopy, 4.f);
                }
                break;
            }
            case 4:
                if (!confirming)
                {
                    s_confirmDelete = p.name;
                    s_confirmAt = now;
                }
                else
                {
                    if (Config::DeleteProfile(p.name)) NotifyInfo("Config deleted", p.name.c_str(), kIconDelete, 3.f);
                    if (s_loaded == p.name) s_loaded.clear();
                    s_confirmDelete.clear();
                }
                break;
            }
            ImGui::PopID();
        }

        if (WideButton("##importconfig", "Import from clipboard", kIconPaste, width, A1(), A2(), false))
        {
            const char* clip = ImGui::GetClipboardText();
            std::string name;
            if (clip && Config::Import(clip, name)) NotifyInfo("Config imported", (name + ", click it to load").c_str(), kIconPaste, 4.f);
            else if (!clip || !*clip) NotifyInfo("Clipboard is empty", "Copy a " CLIENT_NAME " config first", kIconPaste, 3.f);
            else NotifyInfo("Not a config", "Copy a " CLIENT_NAME " config first", kIconPaste, 3.f);
        }
    }
}
