// Game options held by modules (game/options.h, playeroptions.cpp) without the game: tools\optionstest.bat
// `Game` below behaves like the real one: it saves the value an option has at that moment and reads it at the next start.
#include "options.h"
#include "config.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static struct { alignas(8) unsigned char bytes[0x20]; } s_option; // bool at +0x10, int at +0x18
static int s_file = 1, s_notified = 0;
static int& Live() { return *reinterpret_cast<int*>(s_option.bytes + 0x18); }

namespace GameOptions
{
    void* Value(int) { return s_option.bytes + 0x18; }
    bool Notify(int) { return ++s_notified; }
    void SaveGivenBack()
    {
        if (!PlayerOptions::TakeGivenBack().empty()) s_file = Live();
    }
}
static std::wstring s_dir;
std::wstring Config::Directory() { return s_dir; }

static int s_bad = 0;
static void Check(bool ok, const char* what) { printf("%s %s (game %d, options.txt %d)\n", ok ? "ok " : "BAD", what, Live(), s_file), s_bad += !ok; }

// One start of the game, as a process of its own: optionstest <dir> <saved value> <steps>, returns the value it saved.
// on / off = a frame with the module on / off, save = the game saves, 0..9 = the player sets it, forgotten = as Unlock FPS does it
static int Session(int argc, char** argv)
{
    s_file = Live() = atoi(argv[2]);
    GameOptions::Held<uint8_t> held{0x34, 0};
    for (int i = 3; i < argc; ++i)
    {
        if (!strcmp(argv[i], "forgotten")) { if (const int v = PlayerOptions::FirstRun() && !Live() ? PlayerOptions::ForgottenVsync() : 0) PlayerOptions::Keep(0x34, v); }
        else if (!strcmp(argv[i], "on")) held.Apply();
        else if (!strcmp(argv[i], "off")) held.Restore(), GameOptions::SaveGivenBack();
        else if (!strcmp(argv[i], "unload")) held.Restore(); // no game frame after it
        else if (!strcmp(argv[i], "save")) s_file = Live();
        else Live() = atoi(argv[i]);
    }
    return Live() * 10 + s_file;
}

int main(int argc, char** argv)
{
    char tmp[MAX_PATH], exe[MAX_PATH];
    if (argc > 1)
    {
        for (const char* c = argv[1]; *c; ++c) s_dir += wchar_t(*c);
        s_dir += L"1.26.71\\";
        return Session(argc, argv);
    }
    GetTempPathA(MAX_PATH, tmp), GetModuleFileNameA(nullptr, exe, MAX_PATH);
    const std::string dir = std::string(tmp) + "clawz-optionstest-" + std::to_string(GetCurrentProcessId()) + "\\";
    const std::string folders[] = {dir + "1.26.70\\", dir + "1.26.71\\"};
    CreateDirectoryA(dir.c_str(), nullptr);
    for (const auto& f : folders) CreateDirectoryA(f.c_str(), nullptr);
    FILE* logs[2] = {}; // kept open for writing, like the client's own
    auto log = [&](int which, const char* text) {
        if (!logs[which]) logs[which] = _fsopen((folders[which] + "clawz.log").c_str(), "wb", 0x40);
        fputs(text, logs[which]), fflush(logs[which]);
    };
    const std::string file = dir + "clawz-options.txt";
    auto start = [&](const char* steps) {
        const int code = system(("\"\"" + std::string(exe) + "\" " + dir + " " + std::to_string(s_file) + " " + steps + "\"").c_str());
        Live() = code / 10, s_file = code % 10;
    };
    auto fresh = [&](int saved) { DeleteFileA(file.c_str()), s_file = saved; };

    fresh(1), start("on on off off");
    Check(Live() == 1 && s_file == 1, "on and off in one session");
    fresh(1), start("on save"), Check(Live() == 0 && s_file == 0, "the game saves while the module is on");
    start("on save"), start("on off"), Check(Live() == 1 && s_file == 1, "two restarts later: off gives VSync back and saves it");
    start("off"), Check(Live() == 1 && s_file == 1, "and it stays after another start");
    start("0 save off"), Check(Live() == 0 && s_file == 0, "module off: the player's own change is left alone");
    fresh(0), start("off on off"), Check(Live() == 0 && s_file == 0, "a player without VSync keeps it off");
    fresh(1), start("on save unload"), Check(Live() == 1 && s_file == 0, "client unloaded, the game never saves again");
    start("off"), Check(Live() == 1 && s_file == 1, "given back at the next start");
    fresh(1), start("on 2 on save"), start("on off"), Check(Live() == 2 && s_file == 2, "changed in the game's settings while held: the newest counts");
    fresh(1), start("on off on save"), start("off"), Check(Live() == 1, "off and on again");
    fresh(0), start("forgotten off"), Check(Live() == 0 && s_file == 0, "first start, no log knows Unlock FPS: VSync off is the player's");
    log(1, "[10:00:00] module Unlock FPS: ready\n"), fresh(0), start("forgotten off"), Check(Live() == 0 && s_file == 0, "a log without it: the same");
    log(0, "[10:00:00] unlockfps: the game's vsync 0, max fps 0, vibrant visuals 0 -> all off\n");
    fresh(0), start("forgotten off"), Check(Live() == 1 && s_file == 1, "older client, module off now, used in another version: VSync is back at the first start");
    start("0 save"), start("forgotten off"), Check(Live() == 0 && s_file == 0, "only once: turned off by the player afterwards, it stays off");
    fresh(0), start("forgotten on save"), start("on off"), Check(Live() == 1 && s_file == 1, "older client, module still on: back when it is switched off");
    log(1, "[10:00:00] unlockfps: the game's vsync 2, max fps 0, vibrant visuals 0 -> all off\n[10:01:00] unlockfps: the game's vsync 0, max fps 0, vibrant visuals 0 -> all off\n");
    fresh(0), start("forgotten off"), Check(Live() == 2 && s_file == 2, "the log still knows the player's value");
    fresh(0), start("off"), start("forgotten on off"), Check(Live() == 0 && s_file == 0, "only at the first start of the new client");

    for (int i = 0; i < 2; ++i) fclose(logs[i]), DeleteFileA((folders[i] + "clawz.log").c_str()), RemoveDirectoryA(folders[i].c_str());
    DeleteFileA(file.c_str()), RemoveDirectoryA(dir.c_str());
    printf("%s\n", s_bad ? "FAILED" : "ALL OK");
    return s_bad;
}
