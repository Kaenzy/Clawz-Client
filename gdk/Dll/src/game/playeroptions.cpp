// The player's own option values (see playeroptions.h).
#include "playeroptions.h"
#include "config.h"
#include <windows.h>
#include <share.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>

namespace
{
    std::mutex s_lock;
    std::map<int, int> s_values;
    std::set<int> s_givenBack;
    bool s_loaded = false, s_firstRun = false;

    std::wstring File() { return Config::Directory() + L"..\\clawz-options.txt"; }

    void Write()
    {
        const std::wstring file = File(), tmp = file + L".tmp";
        FILE* f = nullptr;
        if (_wfopen_s(&f, tmp.c_str(), L"wb") || !f) return;
        bool ok = fputs("# Your own Minecraft settings while a module holds them: option=value\n", f) >= 0;
        for (const auto& [id, value] : s_values) ok &= fprintf(f, "%x=%d\n", id, value) > 0;
        ok &= !fclose(f);
        if (ok) MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    }

    void Load()
    {
        if (s_loaded) return;
        s_loaded = true;
        FILE* f = nullptr;
        if (_wfopen_s(&f, File().c_str(), L"rb") || !f)
        {
            s_firstRun = GetFileAttributesW(File().c_str()) == INVALID_FILE_ATTRIBUTES;
            if (s_firstRun) Write();
            return;
        }
        char line[128];
        int id = 0, value = 0;
        while (fgets(line, sizeof line, f))
            if (sscanf_s(line, "%x=%d", reinterpret_cast<unsigned*>(&id), &value) == 2) s_values[id] = value;
        fclose(f);
    }
}

namespace PlayerOptions
{
    void Keep(int id, int value)
    {
        std::lock_guard lock(s_lock);
        Load();
        s_givenBack.erase(id);
        const auto [at, added] = s_values.emplace(id, value);
        if (!added && at->second == value) return;
        at->second = value;
        Write();
    }

    bool Get(int id, int& value)
    {
        std::lock_guard lock(s_lock);
        Load();
        const auto at = s_values.find(id);
        if (at == s_values.end()) return false;
        value = at->second;
        return true;
    }

    void GivenBack(int id)
    {
        std::lock_guard lock(s_lock);
        s_givenBack.insert(id);
    }

    std::vector<int> TakeGivenBack()
    {
        std::lock_guard lock(s_lock);
        if (s_givenBack.empty()) return {};
        std::vector<int> ids(s_givenBack.begin(), s_givenBack.end());
        for (int id : ids) s_values.erase(id);
        s_givenBack.clear();
        Write();
        return ids;
    }

    bool FirstRun()
    {
        std::lock_guard lock(s_lock);
        Load();
        return s_firstRun;
    }

    int ForgottenVsync()
    {
        const std::wstring base = Config::Directory() + L"..\\";
        std::vector<std::pair<unsigned long long, std::wstring>> logs; // oldest first
        WIN32_FIND_DATAW dir, file;
        const HANDLE dirs = FindFirstFileW((base + L"1.*").c_str(), &dir);
        if (dirs == INVALID_HANDLE_VALUE) return 0;
        do
        {
            const std::wstring folder = base + dir.cFileName + L"\\";
            const HANDLE files = FindFirstFileW((folder + L"clawz*.log").c_str(), &file);
            if (files == INVALID_HANDLE_VALUE) continue;
            do logs.emplace_back((static_cast<unsigned long long>(file.ftLastWriteTime.dwHighDateTime) << 32) | file.ftLastWriteTime.dwLowDateTime, folder + file.cFileName);
            while (FindNextFileW(files, &file));
            FindClose(files);
        } while (FindNextFileW(dirs, &dir));
        FindClose(dirs);
        std::sort(logs.begin(), logs.end());
        int found = 0;
        for (const auto& [time, path] : logs)
        {
            FILE* f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO); // this client is writing to one of them
            if (!f) continue;
            constexpr char kLine[] = "unlockfps: the game's vsync ";
            char line[1024];
            while (fgets(line, sizeof line, f))
                if (const char* at = strstr(line, kLine))
                {
                    const int vsync = atoi(at + sizeof kLine - 1);
                    if (vsync || !found) found = vsync ? vsync : 1; // 0: saved as off by then, so the game's default
                }
            fclose(f);
        }
        return found;
    }
}
