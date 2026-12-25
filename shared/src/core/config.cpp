#include "config.h"
#include "paths.h"
#include "menu.h"
#include "modules.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>

namespace
{
    std::wstring s_path;
    std::string s_lastSaved;
    ULONGLONG s_lastCheck = 0;

    // Saved configs (profiles).
    std::string s_active, s_activeText; // active config's name and its module state as last loaded / saved
    std::string s_undo, s_undoActive;   // state before the last load
    std::vector<Config::Profile> s_profiles;
    bool s_profilesStale = true;
    ULONGLONG s_profilesAt = 0, s_modifiedAt = 0;
    bool s_modified = false;

    // clawz.cfg in the version's data folder (paths.h).
    const std::wstring& Path()
    {
        if (s_path.empty()) s_path = Paths::DirW() + L"clawz.cfg";
        return s_path;
    }

    // `profile` = modules only, for a saved config (no [client] section, no pinned flags).
    std::string Serialize(bool profile = false)
    {
        std::string out;
        if (!profile)
        {
            out = "# " CLIENT_NAME " client settings\n[client]\n";
            Menu::WriteConfig(out);
            if (!s_active.empty()) out += "activeConfig=" + s_active + "\n";
        }
        char line[256];
        for (Module* m : Modules::All())
        {
            snprintf(line, sizeof line, "\n[module:%s]\nenabled=%d\nkey=%d\nhudX=%.4f\nhudY=%.4f\nhudRight=%d\nhudScale=%.3f\n", m->name, m->enabled || m->enableWhenFound,
                     m->key, m->hudX, m->hudY, m->hudRight, m->hudScale);
            out += line;
            if (!profile)
            {
                snprintf(line, sizeof line, "pinned=%d\n", m->pinned);
                out += line;
            }
            for (const Setting& s : m->settings)
            {
                switch (s.type)
                {
                case Setting::Type::Toggle: snprintf(line, sizeof line, "set:%s=%d\n", s.name, s.on); break;
                case Setting::Type::Slider: snprintf(line, sizeof line, "set:%s=%.3f\n", s.name, s.value); break;
                case Setting::Type::Choice: snprintf(line, sizeof line, "set:%s=%d\n", s.name, s.choice); break;
                case Setting::Type::Color: snprintf(line, sizeof line, "set:%s=%08X\n", s.name, s.color); break;
                case Setting::Type::Key: snprintf(line, sizeof line, "set:%s=%d\n", s.name, s.key); break;
                }
                out += line;
            }
            std::string extra;
            m->WriteExtra(extra);
            out += extra;
        }
        return out;
    }

    Module* FindModule(const char* name)
    {
        for (Module* m : Modules::All())
            if (!strcmp(m->name, name)) return m;
        return nullptr;
    }

    void ApplySetting(Setting& s, const char* v)
    {
        switch (s.type)
        {
        case Setting::Type::Toggle: s.on = atoi(v) != 0; s.anim = s.on ? 1.f : 0.f; break;
        case Setting::Type::Slider:
        {
            float f = static_cast<float>(atof(v));
            s.value = f < s.min ? s.min : f > s.max ? s.max : f;
            break;
        }
        case Setting::Type::Choice:
        {
            int c = atoi(v);
            if (c >= 0 && c < static_cast<int>(s.choices.size())) s.choice = c;
            break;
        }
        case Setting::Type::Color: s.color = static_cast<uint32_t>(strtoul(v, nullptr, 16)); break;
        case Setting::Type::Key: s.key = atoi(v); break;
        }
    }

    // Applies config text. `client` = also the [client] section (clawz.cfg); `reset` = every module goes
    // back to its defaults (off, default key/settings/position) first, so a saved config is reproduced
    // exactly. Returns the number of module sections read.
    int ApplyText(const std::string& text, bool client, bool reset, bool snapAnimations)
    {
        std::unordered_map<Module*, bool> enable;
        std::vector<Module*> order;
        auto wantEnabled = [&](Module* m, bool on) {
            if (enable.emplace(m, on).second) order.push_back(m);
            else enable[m] = on;
        };
        if (reset)
            for (Module* m : Modules::All())
            {
                m->ResetSettings();
                m->key = m->defaultKey;
                m->hudX = m->hudY = -1.f;
                m->hudRight = false;
                m->hudScale = 1.f;
                wantEnabled(m, false);
            }
        Module* current = nullptr;
        bool inClient = false;
        int sections = 0;
        char line[512];
        for (size_t pos = 0; pos < text.size();)
        {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) end = text.size();
            const size_t len = std::min(end - pos, sizeof line - 1);
            memcpy(line, text.data() + pos, len);
            line[len] = 0;
            pos = end + 1;
            line[strcspn(line, "\r\n")] = 0;
            if (!line[0] || line[0] == '#') continue;
            if (line[0] == '[')
            {
                char* close = strchr(line, ']');
                if (close) *close = 0;
                inClient = !strcmp(line + 1, "client");
                current = !strncmp(line + 1, "module:", 7) ? FindModule(line + 8) : nullptr;
                sections += current != nullptr;
                continue;
            }
            char* eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            const char *key = line, *value = eq + 1;
            if (inClient)
            {
                if (!client) continue;
                if (!strcmp(key, "activeConfig")) s_active = value;
                else Menu::ReadConfig(key, value);
                continue;
            }
            if (!current) continue;
            if (!strcmp(key, "enabled")) wantEnabled(current, atoi(value) != 0);
            else if (!strcmp(key, "key")) current->key = atoi(value);
            else if (!strcmp(key, "hudX")) current->hudX = static_cast<float>(atof(value));
            else if (!strcmp(key, "hudY")) current->hudY = static_cast<float>(atof(value));
            else if (!strcmp(key, "hudRight")) current->hudRight = atoi(value) != 0;
            else if (!strcmp(key, "hudScale")) current->hudScale = std::clamp(static_cast<float>(atof(value)), 0.5f, 3.f);
            else if (!strcmp(key, "pinned")) { if (client) current->pinned = atoi(value) != 0; }
            else if (!strncmp(key, "set:", 4))
            {
                for (Setting& s : current->settings)
                    if (!strcmp(s.name, key + 4)) ApplySetting(s, value);
            }
            else if (!strncmp(key, "x:", 2)) current->ReadExtra(key + 2, value);
        }
        // Enable last, so modules start with their saved options in place.
        for (Module* m : order)
        {
            Modules::SetEnabled(*m, enable[m]);
            if (snapAnimations) m->switchAnim = m->enabled ? 1.f : 0.f;
        }
        return sections;
    }

    bool ReadFile(const std::wstring& path, std::string& out)
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return false;
        out.clear();
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
        fclose(f);
        return true;
    }
    // Temp file + swap, so a crash mid-write never leaves a broken file.
    bool WriteFile(const std::wstring& path, const std::string& text)
    {
        const std::wstring tmp = path + L".tmp";
        FILE* f = nullptr;
        if (_wfopen_s(&f, tmp.c_str(), L"wb") || !f) return false;
        const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
        fclose(f);
        return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }

    std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); } // names are ASCII (ValidName)
    std::wstring ProfileDir();
    std::wstring ProfilePath(const std::string& name) { return ProfileDir() + Widen(name) + L".cfg"; }
    // A config file minus its "# ... config: name" header line.
    std::string Body(const std::string& file) { return file.rfind("#", 0) == 0 ? file.substr(std::min(file.find('\n') + 1, file.size())) : file; }
}

namespace Config
{
    std::wstring Directory()
    {
        const std::wstring& path = Path();
        return path.substr(0, path.find_last_of(L'\\') + 1);
    }
}

namespace
{
    std::wstring ProfileDir()
    {
        const std::wstring dir = Config::Directory() + L"configs\\";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir;
    }
}

namespace Config
{
    bool ValidName(const std::string& name)
    {
        if (name.empty() || name.size() > 24 || name.front() == ' ' || name.back() == ' ' || name.back() == '.') return false;
        for (char c : name)
            if (!isalnum(static_cast<unsigned char>(c)) && !strchr(" _-.()", c)) return false;
        return true;
    }

    const std::vector<Profile>& Profiles()
    {
        const ULONGLONG now = GetTickCount64();
        if (!s_profilesStale && now - s_profilesAt < 3000) return s_profiles;
        s_profilesStale = false;
        s_profilesAt = now;
        s_profiles.clear();
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((ProfileDir() + L"*.cfg").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return s_profiles;
        do
        {
            std::wstring file = fd.cFileName;
            file.resize(file.size() - 4);
            std::string name;
            for (wchar_t c : file) name += c < 128 ? static_cast<char>(c) : '?';
            if (!ValidName(name)) continue;
            Profile p;
            p.name = name;
            p.savedAt = (static_cast<unsigned long long>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
            std::string text;
            if (ReadFile(ProfilePath(name), text))
                for (size_t at = 0; (at = text.find("\nenabled=1", at)) != std::string::npos; ++at) ++p.modulesOn;
            s_profiles.push_back(p);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(s_profiles.begin(), s_profiles.end(), [](const Profile& a, const Profile& b) { return _stricmp(a.name.c_str(), b.name.c_str()) < 0; });
        return s_profiles;
    }

    bool SaveProfile(const std::string& name)
    {
        if (!ValidName(name)) return false;
        std::string text = Serialize(true);
        if (!WriteFile(ProfilePath(name), "# " CLIENT_NAME " config: " + name + "\n" + text)) return false;
        s_active = name;
        s_activeText = std::move(text);
        s_modified = false;
        s_profilesStale = true;
        Log("config: saved \"%s\"", name.c_str());
        return true;
    }

    bool LoadProfile(const std::string& name)
    {
        std::string text;
        if (!ValidName(name) || !ReadFile(ProfilePath(name), text)) return false;
        s_undo = Serialize(true);
        s_undoActive = s_active;
        const int sections = ApplyText(text, false, true, false);
        s_active = name;
        s_activeText = Serialize(true);
        s_modified = false;
        // Imported / older files: rewrite in the current format, so "unsaved changes" compares like with like.
        if (Body(text) != s_activeText) WriteFile(ProfilePath(name), "# " CLIENT_NAME " config: " + name + "\n" + s_activeText);
        Log("config: loaded \"%s\" (%d modules)", name.c_str(), sections);
        return true;
    }

    bool DeleteProfile(const std::string& name)
    {
        if (!ValidName(name) || !DeleteFileW(ProfilePath(name).c_str())) return false;
        if (s_active == name) s_active.clear(), s_activeText.clear();
        s_profilesStale = true;
        return true;
    }

    bool RenameProfile(const std::string& from, const std::string& to)
    {
        if (!ValidName(from) || !ValidName(to)) return false;
        if (from == to) return true;
        // Case-only renames are fine (same file); any other existing name is not overwritten.
        if (_stricmp(from.c_str(), to.c_str()) && GetFileAttributesW(ProfilePath(to).c_str()) != INVALID_FILE_ATTRIBUTES) return false;
        std::string text;
        if (!ReadFile(ProfilePath(from), text)) return false;
        // The header carries the name too (shown when the file is shared).
        if (!WriteFile(ProfilePath(from), "# " CLIENT_NAME " config: " + to + "\n" + Body(text))) return false;
        if (!MoveFileExW(ProfilePath(from).c_str(), ProfilePath(to).c_str(), 0)) return false;
        if (s_active == from) s_active = to;
        if (s_undoActive == from) s_undoActive = to;
        s_profilesStale = true;
        return true;
    }

    const std::string& ActiveProfile() { return s_active; }

    bool ActiveModified()
    {
        if (s_active.empty()) return false;
        const ULONGLONG now = GetTickCount64();
        if (now - s_modifiedAt > 400)
        {
            s_modifiedAt = now;
            s_modified = Serialize(true) != s_activeText;
        }
        return s_modified;
    }

    std::string Export(const std::string& name)
    {
        std::string text;
        return ValidName(name) && ReadFile(ProfilePath(name), text) ? text : std::string();
    }

    bool Import(const std::string& text, std::string& name)
    {
        if (text.find("[module:") == std::string::npos) return false;
        // Name from the header line (Export), made valid and unique.
        std::string base;
        const std::string tag = "config: ";
        const size_t at = text.find(tag), eol = text.find_first_of("\r\n");
        if (at != std::string::npos && at < eol)
            for (char c : text.substr(at + tag.size(), eol - at - tag.size()))
                if (base.size() < 20 && (isalnum(static_cast<unsigned char>(c)) || strchr(" _-.()", c))) base += c;
        while (!base.empty() && (base.back() == ' ' || base.back() == '.')) base.pop_back();
        while (!base.empty() && base.front() == ' ') base.erase(0, 1);
        if (base.empty()) base = "Imported";
        name = base;
        for (int i = 2; GetFileAttributesW(ProfilePath(name).c_str()) != INVALID_FILE_ATTRIBUTES; ++i) name = base + " " + std::to_string(i);
        // Keep only what a config holds: drop a [client] section and pinned flags if someone shares clawz.cfg itself.
        std::string body;
        bool skip = false;
        for (size_t pos = 0; pos < text.size();)
        {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) end = text.size();
            std::string ln = text.substr(pos, end - pos);
            pos = end + 1;
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            if (!ln.empty() && ln[0] == '[') skip = ln == "[client]";
            if (skip || (!ln.empty() && ln[0] == '#') || ln.rfind("pinned=", 0) == 0) continue;
            body += ln + "\n";
        }
        if (!WriteFile(ProfilePath(name), "# " CLIENT_NAME " config: " + name + "\n" + body)) return false;
        s_profilesStale = true;
        Log("config: imported \"%s\"", name.c_str());
        return true;
    }

    bool CanUndo() { return !s_undo.empty(); }

    void Undo()
    {
        if (s_undo.empty()) return;
        ApplyText(s_undo, false, true, false);
        s_active = s_undoActive;
        s_undo.clear();
        // Back to the earlier config: compare against its file again.
        std::string text;
        if (!s_active.empty() && ReadFile(ProfilePath(s_active), text)) s_activeText = Body(text);
        else s_activeText = Serialize(true);
        s_modifiedAt = 0;
    }
}

namespace Config
{
    void Load()
    {
        std::string text;
        if (!ReadFile(Path(), text))
        {
            Log("config: no saved settings yet");
            return;
        }
        const int sections = ApplyText(text, true, false, true);
        s_lastSaved = Serialize();
        // What the active config looks like on disk, for "unsaved changes".
        std::string saved;
        if (!s_active.empty() && ReadFile(ProfilePath(s_active), saved)) s_activeText = Body(saved);
        else s_active.clear();
        Log("config: loaded %d modules from %ls%s%s", sections, Path().c_str(), s_active.empty() ? "" : ", active config ", s_active.c_str());
    }

    void Save()
    {
        std::string text = Serialize();
        if (text == s_lastSaved) return;
        // Write to a temp file and swap, so a crash mid-write never leaves a broken config.
        std::wstring tmp = Path() + L".tmp";
        FILE* f = nullptr;
        if (_wfopen_s(&f, tmp.c_str(), L"w") || !f) return;
        fputs(text.c_str(), f);
        fclose(f);
        if (MoveFileExW(tmp.c_str(), Path().c_str(), MOVEFILE_REPLACE_EXISTING)) s_lastSaved = std::move(text);
    }

    void Tick()
    {
        ULONGLONG now = GetTickCount64();
        if (now - s_lastCheck < 2000) return;
        s_lastCheck = now;
        Save();
    }
}
