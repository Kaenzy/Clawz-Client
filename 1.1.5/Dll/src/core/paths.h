#pragma once
// Clawz 1.1.5 data folder: the game's LocalState (clawz.cfg, clawz-waypoints.txt, configs\...). The game is a UWP app,
// so its temp dir is ...\Packages\<family>\AC\Temp\ (log and debug files) and settings belong in ...\LocalState\.
#include <windows.h>
#include <string>

namespace Paths
{
    inline const std::wstring& DirW()
    {
        static const std::wstring dir = [] {
            wchar_t temp[MAX_PATH];
            GetTempPathW(MAX_PATH, temp);
            std::wstring d = temp;
            const size_t ac = d.rfind(L"\\AC\\Temp");
            if (ac != std::wstring::npos)
            {
                const std::wstring local = d.substr(0, ac) + L"\\LocalState\\";
                if (GetFileAttributesW(local.c_str()) != INVALID_FILE_ATTRIBUTES) d = local;
            }
            // The client was called Nova: carry its settings and waypoints over once (TRUE = keep an existing file).
            CopyFileW((d + L"nova.cfg").c_str(), (d + L"clawz.cfg").c_str(), TRUE);
            CopyFileW((d + L"nova-waypoints.txt").c_str(), (d + L"clawz-waypoints.txt").c_str(), TRUE);
            return d;
        }();
        return dir;
    }

    // Log and debug files (folder with a trailing backslash).
    inline void Temp(wchar_t* out) { GetTempPathW(MAX_PATH, out); }
}
