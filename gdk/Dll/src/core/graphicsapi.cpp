#include "graphicsapi.h"
#include "menu.h"
#include "paths.h"
#include <fstream>
#include <sstream>
#include <vector>

namespace
{
    std::wstring File() { return Paths::DirW() + L"..\\launcher.cfg"; }
    bool Lines(std::vector<std::string>& lines) // false = it is there but can't be read
    {
        std::ifstream in(File().c_str());
        if (!in) return GetFileAttributesW(File().c_str()) == INVALID_FILE_ATTRIBUTES;
        for (std::string line; std::getline(in, line);)
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
        return !in.bad();
    }
    int s_next = 0;
    ULONGLONG s_read = 0;
}

namespace GraphicsApi
{
    int Next()
    {
        const ULONGLONG now = GetTickCount64();
        if (s_read && now - s_read < 1000) return s_next;
        s_read = now;
        if (std::vector<std::string> lines; Lines(lines))
        {
            s_next = 0;
            for (const std::string& line : lines)
                if (line == "directx=11" || line == "directx=12") s_next = line.back() == '1' ? 11 : 12;
        }
        return s_next;
    }

    void SetNext(int version)
    {
        std::vector<std::string> lines;
        const std::wstring file = File(), fresh = file + L".new";
        bool ok = Lines(lines); // never writes over what it couldn't read
        if (ok)
        {
            std::erase_if(lines, [](const std::string& line) { return line.starts_with("directx="); });
            if (version) lines.push_back("directx=" + std::to_string(version));
            std::ofstream out(fresh.c_str(), std::ios::trunc);
            for (const std::string& line : lines) out << line << "\n";
            out.close();
            ok = out.good() && MoveFileExW(fresh.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        Log("graphicsapi: DirectX %d (0 = default) from the next start %s", version, ok ? "saved" : "FAILED");
        s_read = 0; // shows what is in the file
    }
}
