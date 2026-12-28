// See discord.h. Protocol: github.com/discord/discord-rpc, documentation/hard-mode.md: pipe discord-ipc-0..9, frames of
// opcode + length (32 bit each) + JSON, sent as one piece. Closing the pipe takes the activity off the profile.
#include "discord.h"
#include "paths.h"
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <thread>

void Log(const char* fmt, ...);

namespace
{
#ifdef CLAWZ_HOST
    constexpr char kApp[] = "1"; // the test host has its own pipe (hosttest.py discord) and never talks to the real Discord
#else
    constexpr char kApp[] = "1587189081845006521"; // "Clawz" on discord.com/developers: public, no secret
#endif
    constexpr DWORD kLook = 2000;            // ms between two looks at the switch and the pipe
    constexpr ULONGLONG kRetry = 15000;      // ms between two tries to reach Discord
    constexpr uint32_t kMaxFrame = 64 * 1024;
    // The second line of the status, another one at each start of the game. Short: Discord cuts long lines. No " or \ (JSON).
    constexpr const char* kLines[] = {
        "One block at a time",
        "Dig deep, dream big",
        "Make today legendary",
        "Stay curious, keep exploring",
        "Good things take time and blocks",
        "The best adventure starts now",
    };
    enum Op : uint32_t { Handshake, Frame, Close, Ping, Pong };

    HANDLE s_stop = nullptr, s_pipe = INVALID_HANDLE_VALUE;
    bool s_shown = false;
    std::thread& s_thread = *new std::thread; // never destroyed: see watchdog.cpp

    void Disconnect()
    {
        if (s_pipe != INVALID_HANDLE_VALUE) CloseHandle(s_pipe);
        s_pipe = INVALID_HANDLE_VALUE;
        s_shown = false;
    }

    bool Send(Op op, const std::string& json)
    {
        const uint32_t head[2] = {op, static_cast<uint32_t>(json.size())};
        std::string data(reinterpret_cast<const char*>(head), sizeof head);
        data += json;
        DWORD written = 0;
        return WriteFile(s_pipe, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size();
    }

    bool Connect()
    {
#ifdef CLAWZ_HOST
        wchar_t base[MAX_PATH] = {};
        if (!GetEnvironmentVariableW(L"CLAWZ_DISCORD_PIPE", base, MAX_PATH)) return false;
#else
        const wchar_t base[] = L"\\\\.\\pipe\\discord-ipc-";
#endif
        for (int i = 0; i < 10 && s_pipe == INVALID_HANDLE_VALUE; ++i)
            s_pipe = CreateFileW((base + std::to_wstring(i)).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        return s_pipe != INVALID_HANDLE_VALUE && Send(Handshake, std::string(R"({"v":1,"client_id":")") + kApp + "\"}");
    }

    bool Show()
    {
        FILETIME start{}, unused{}; // the game's start: a new copy of the client doesn't begin again at 0
        GetProcessTimes(GetCurrentProcess(), &start, &unused, &unused, &unused);
        const int64_t since = static_cast<int64_t>((static_cast<uint64_t>(start.dwHighDateTime) << 32 | start.dwLowDateTime) / 10000) - 11644473600000;
        const char* line = kLines[since / 1000 % std::size(kLines)];
        #define CLAWZ_LINK "https://github.com/Kaenzy/Clawz-Client"
        char json[1024];
        snprintf(json, sizeof json,
                 R"({"cmd":"SET_ACTIVITY","nonce":"1","args":{"pid":%lu,"activity":{"type":0,)"
                 R"("details":"Playing Minecraft with Clawz","details_url":")" CLAWZ_LINK R"(","state":"%s",)"
                 R"("timestamps":{"start":%lld},"assets":{"large_image":"clawz","large_text":"Clawz on GitHub","large_url":")" CLAWZ_LINK R"("},)"
                 R"("buttons":[{"label":"Get Clawz","url":")" CLAWZ_LINK R"("}]}}})",
                 GetCurrentProcessId(), line, static_cast<long long>(since));
        #undef CLAWZ_LINK
        return Send(Frame, json);
    }

    // Reads what has come, without waiting. False: the connection is over.
    bool Receive()
    {
        for (;;)
        {
            uint32_t head[2];
            DWORD peeked = 0, waiting = 0, got = 0;
            if (!PeekNamedPipe(s_pipe, head, sizeof head, &peeked, &waiting, nullptr)) return false;
            if (peeked < sizeof head) return true;
            if (head[1] > kMaxFrame) return false;
            if (waiting < sizeof head + head[1]) return true; // the rest is on its way
            std::string data(sizeof head + head[1], '\0');
            if (!ReadFile(s_pipe, data.data(), static_cast<DWORD>(data.size()), &got, nullptr) || got != data.size()) return false;
            data.erase(0, sizeof head);
            if (head[0] == Ping && !Send(Pong, data)) return false;
            if (head[0] == Close || data.find(R"("evt":"ERROR")") != std::string::npos) Log("discord: %.300s", data.c_str());
            if (head[0] == Close) return false;
            if (head[0] == Frame && !s_shown) // the answer to the handshake
            {
                if (!Show()) return false;
                s_shown = true;
                Log("discord: shown");
            }
        }
    }

    // The launcher's switch. The file is only read when it has changed.
    bool SwitchedOn()
    {
        static FILETIME seen{};
        static bool on = true;
        const std::wstring path = Paths::DirW() + L"..\\launcher.cfg";
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) return on;
        if (!CompareFileTime(&info.ftLastWriteTime, &seen)) return on;
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) return on; // being written: next time
        char text[4096];
        DWORD size = 0;
        if (ReadFile(file, text, sizeof text, &size, nullptr))
        {
            on = ("\n" + std::string(text, size)).find("\ndiscord=0") == std::string::npos;
            seen = info.ftLastWriteTime;
        }
        CloseHandle(file);
        return on;
    }

    void Run()
    {
        ULONGLONG next = 0;
        do
        {
            const bool open = s_pipe != INVALID_HANDLE_VALUE;
            if (!SwitchedOn())
            {
                if (open) Disconnect(), Log("discord: switched off");
                next = 0;
            }
            else if (open ? !Receive() : GetTickCount64() >= next)
            {
                Disconnect(); // it was closed, or this is a new try
                next = GetTickCount64() + kRetry;
                if (!open && !Connect()) Disconnect();
            }
        } while (WaitForSingleObject(s_stop, s_pipe != INVALID_HANDLE_VALUE && !s_shown ? 200 : kLook) == WAIT_TIMEOUT);
        Disconnect();
    }
}

namespace Discord
{
    void Start()
    {
        if (!kApp[0]) return;
        s_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (s_stop) s_thread = std::thread(Run);
    }

    void Shutdown()
    {
        if (!s_thread.joinable()) return;
        SetEvent(s_stop);
        CancelSynchronousIo(s_thread.native_handle()); // Discord isn't reading: don't wait for it
        s_thread.join();
        CloseHandle(s_stop);
    }
}
