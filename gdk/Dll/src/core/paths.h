#pragma once
// Data folder: %LOCALAPPDATA%\Clawz\<game version>\ (clawz.cfg, clawz.log, configs\, and the debug /
// injector control files clawz.page, clawz.shot, clawz.unload). The GDK game is a normal Win32 process
// (no AppContainer), so there is no AC\Temp or LocalState folder to use as in the 1.1.5 client.
#include "gameversion.h"
#include <windows.h>
#include <string>

namespace Paths
{
    inline const std::wstring& DirW()
    {
        static const std::wstring dir = [] {
            wchar_t base[MAX_PATH] = {};
            if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH)) GetTempPathW(MAX_PATH, base);
            std::wstring d = std::wstring(base) + L"\\Clawz";
            CreateDirectoryW(d.c_str(), nullptr);
            d += L"\\" CLAWZ_WIDE(CLIENT_VERSION) L"\\";
            CreateDirectoryW(d.c_str(), nullptr);
            return d;
        }();
        return dir;
    }

    // Drop-in for GetTempPathW / GetTempPathA (folder with a trailing backslash).
    inline void Temp(wchar_t* out) { wcscpy_s(out, MAX_PATH, DirW().c_str()); }
    inline void Temp(char* out)
    {
        if (!WideCharToMultiByte(CP_ACP, 0, DirW().c_str(), -1, out, MAX_PATH, nullptr, nullptr)) out[0] = 0;
    }
}
