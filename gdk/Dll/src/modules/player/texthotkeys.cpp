// Text Hotkeys: a key sends a chat message or a /command. Any number of them, kept in clawz-messages.txt next to clawz.cfg
// and not in the config itself: a config can be shared, and a message may be a "/login ...".
#include "common.h"
#include "config.h"
#include "form.h"
#include "servertext.h"
#include <memory>
#include <utility>

namespace
{
    using namespace ModuleUtil;

    class TextHotkeys : public Module
    {
    public:
        TextHotkeys() : Module("Text Hotkeys", "Sends chat messages with a key", Category::Misc)
        {
            available = ServerText::InstallSay();
            Load();
        }

        void OnKey(int vk) override
        {
            for (const auto& e : m_entries)
                if (e->key == vk) ServerText::Say(e->text);
        }

        bool SettingsPageFirst() const override { return true; }
        void OnSettingsPage(float width) override
        {
            Theme::Section("MESSAGES");
            if (m_editing == kNew) Editor(width);
            else if (Theme::Button("##addtext", "Add message", 0xE710 /* plus */, width)) Edit(kNew);
            ImGui::Dummy({0, 4});
            int remove = -1;
            for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
            {
                if (m_editing == i)
                {
                    Editor(width);
                    continue;
                }
                Entry& e = *m_entries[i];
                char id[24];
                snprintf(id, sizeof id, "text%d", i);
                const int r = Theme::ListRow(id, e.text, e.key ? Theme::KeyText(e.key) : "No key yet", Theme::Accent(e.key ? 1.f : 0.3f), e.hover, width, true, true);
                if (r == 2) remove = i;
                else if (r) Edit(i);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f); // list rows sit 6 px apart
            }
            if (remove >= 0)
            {
                m_entries.erase(m_entries.begin() + remove);
                if (m_editing > remove) --m_editing;
                Save();
            }
            if (m_entries.empty() && m_editing == kNone) ImGui::TextDisabled("  No messages yet.");
        }

        void ExtraKeys(std::vector<ExtraKey>& out) override
        {
            bool changed = false; // in the Keybinds window
            for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
            {
                Entry& e = *m_entries[i];
                out.push_back({m_editing == i ? &m_editKey : &e.key, e.text});
                changed |= std::exchange(e.savedKey, e.key) != e.key;
            }
            if (changed) Save();
        }

    private:
        struct Entry
        {
            char text[256] = "";
            int key = 0, savedKey = 0;
            float hover = 0.f;
        };
        std::vector<std::unique_ptr<Entry>> m_entries; // the menu keeps pointers to the keys

        // The open editor: an entry's index, kNew = one that isn't in the list yet, kNone = closed.
        static constexpr int kNone = -1, kNew = -2;
        int m_editing = kNone, m_editKey = 0, m_editShow = 0; // m_editShow: frames left in which the page scrolls to it
        char m_editText[sizeof Entry::text] = "";
        float m_editHover = 0.f;
        bool m_editFocus = false, m_editTried = false;

        void Edit(int i)
        {
            m_editing = i, m_editShow = 3, m_editFocus = true, m_editTried = false;
            m_editKey = i == kNew ? 0 : m_entries[i]->key;
            snprintf(m_editText, sizeof m_editText, "%s", i == kNew ? "" : m_entries[i]->text);
        }

        void Editor(float width)
        {
            const float inner = Theme::CardInner(width);
            const char* text = m_editText + strspn(m_editText, " ");
            ImGui::PushID("textedit");
            Theme::BeginCard(width);
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {6.f, 8.f});
            bool save = Theme::TextField("text", nullptr, "Message or /command", m_editText, sizeof m_editText, inner, false, m_editTried && !*text,
                                         std::exchange(m_editFocus, false));
            Theme::KeyField("key", "Key", m_editKey, m_editHover, inner);
            const bool binding = State::bindingKey;
            const int button = Theme::Buttons("buttons", m_editing == kNew ? "Add" : "Save", "Cancel", inner);
            ImGui::PopStyleVar();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetStyle().ItemSpacing.y - 8.f); // the card expects the page's spacing after its last widget
            Theme::EndCard(m_editShow > 0);
            if (m_editShow > 0) --m_editShow;
            ImGui::PopID();
            if (binding) return;

            if (button == 2 || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) m_editing = kNone;
            else if (save || button == 1)
            {
                m_editTried = true;
                if (!*text) return void(m_editFocus = true);
                const bool added = m_editing == kNew;
                if (added) m_entries.push_back(std::make_unique<Entry>());
                Entry& e = added ? *m_entries.back() : *m_entries[m_editing];
                snprintf(e.text, sizeof e.text, "%s", text);
                e.key = e.savedKey = m_editKey;
                m_editing = kNone;
                Save();
                if (added && !enabled) Modules::SetEnabled(*this, true);
            }
        }

        // key|text
        static std::wstring File() { return Config::Directory() + L"clawz-messages.txt"; }
        void Save() const
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, File().c_str(), L"wb") || !f) return;
            for (const auto& e : m_entries) fprintf(f, "%d|%s\n", e->key, e->text);
            fclose(f);
        }
        void Load()
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, File().c_str(), L"rb") || !f) return;
            char line[sizeof Entry::text + 16];
            while (fgets(line, sizeof line, f))
            {
                line[strcspn(line, "\r\n")] = 0;
                const char* bar = strchr(line, '|');
                const int key = atoi(line);
                if (!bar || !bar[1] || key < 0 || key > 255) continue;
                m_entries.push_back(std::make_unique<Entry>());
                snprintf(m_entries.back()->text, sizeof Entry::text, "%s", bar + 1);
                m_entries.back()->key = m_entries.back()->savedKey = key;
            }
            fclose(f);
        }
    };
}

Module* CreateTextHotkeys() { return new TextHotkeys(); }
