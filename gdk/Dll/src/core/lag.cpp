#ifdef CLAWZ_DEV
#include "lag.h"
#include "menu.h"
#include "paths.h"
#include <MinHook.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;
    using Socket = UINT_PTR;
    struct Buffer { ULONG size; char* data; }; // WSABUF
    using SendToFn = int(__stdcall*)(Socket, const char*, int, int, const void*, int);
    using WsaSendToFn = int(__stdcall*)(Socket, Buffer*, DWORD, DWORD*, DWORD, const void*, int, OVERLAPPED*, void*);
    using GetOptionFn = int(__stdcall*)(Socket, int, int, char*, int*);
    SendToFn oSendTo = nullptr;
    WsaSendToFn oWsaSendTo = nullptr;
    GetOptionFn s_getOption = nullptr;

    struct Packet
    {
        Clock::time_point due;
        Socket socket;
        int flags;
        std::vector<char> data, to;
    };
    std::mutex s_lock;
    std::condition_variable s_wake;
    std::deque<Packet> s_queue; // one delay for all, so it stays in order
    std::thread s_thread;
    std::chrono::milliseconds s_delay{0};
    bool s_running = false;
    std::atomic<unsigned> s_held{0}, s_passed{0};

    bool Keep(Socket socket, int flags, std::vector<char>&& data, const void* to, int toSize)
    {
        int type = 0, size = sizeof type;
        if (!to || toSize <= 0 || s_getOption(socket, 0xFFFF, 0x1008, reinterpret_cast<char*>(&type), &size) || type != 2) return false; // SO_TYPE, SOCK_DGRAM
        const char* address = static_cast<const char*>(to);
        std::lock_guard lock(s_lock);
        if (!s_running) return false;
        s_queue.push_back({Clock::now() + s_delay, socket, flags, std::move(data), {address, address + toSize}});
        if (!s_held++) Log("lag: the game sends with it");
        s_wake.notify_one();
        return true;
    }
    int __stdcall hkSendTo(Socket socket, const char* data, int size, int flags, const void* to, int toSize)
    {
        if (data && size >= 0 && Keep(socket, flags, {data, data + size}, to, toSize)) return size;
        return oSendTo(socket, data, size, flags, to, toSize);
    }
    int __stdcall hkWsaSendTo(Socket socket, Buffer* buffers, DWORD count, DWORD* sent, DWORD flags, const void* to, int toSize, OVERLAPPED* overlapped, void* done)
    {
        if (!overlapped && !done && buffers)
        {
            std::vector<char> data;
            for (DWORD i = 0; i < count; i++) data.insert(data.end(), buffers[i].data, buffers[i].data + buffers[i].size);
            const DWORD size = DWORD(data.size());
            if (Keep(socket, int(flags), std::move(data), to, toSize))
            {
                if (sent) *sent = size;
                return 0;
            }
        }
        else if (!s_passed++) Log("lag: packets sent in the background aren't held back");
        return oWsaSendTo(socket, buffers, count, sent, flags, to, toSize, overlapped, done);
    }
    void Run()
    {
        std::unique_lock lock(s_lock);
        while (s_running || !s_queue.empty())
        {
            if (s_queue.empty()) { s_wake.wait(lock); continue; }
            if (const auto due = s_queue.front().due; s_running && Clock::now() < due) { s_wake.wait_until(lock, due); continue; }
            Packet p = std::move(s_queue.front());
            s_queue.pop_front();
            lock.unlock();
            oSendTo(p.socket, p.data.data(), int(p.data.size()), p.flags, p.to.data(), int(p.to.size()));
            lock.lock();
        }
    }
}

namespace Lag
{
    void Start()
    {
        FILE* f = nullptr;
        int ms = 0;
        if (_wfopen_s(&f, (Paths::DirW() + L"clawz.lag").c_str(), L"r") || !f) return;
        if (fscanf_s(f, "%d", &ms) != 1) ms = 0;
        fclose(f);
        const HMODULE ws = GetModuleHandleW(L"ws2_32.dll");
        if (ms <= 0 || ms > 5000 || !ws) return;
        s_getOption = reinterpret_cast<GetOptionFn>(GetProcAddress(ws, "getsockopt"));
        s_delay = std::chrono::milliseconds(ms);
        void *a = reinterpret_cast<void*>(GetProcAddress(ws, "sendto")), *b = reinterpret_cast<void*>(GetProcAddress(ws, "WSASendTo"));
        const bool ok = s_getOption && a && b && MH_CreateHook(a, &hkSendTo, reinterpret_cast<void**>(&oSendTo)) == MH_OK &&
                        MH_CreateHook(b, &hkWsaSendTo, reinterpret_cast<void**>(&oWsaSendTo)) == MH_OK;
        if (ok)
        {
            s_running = true;
            s_thread = std::thread(Run);
            MH_EnableHook(a), MH_EnableHook(b);
        }
        Log("lag: +%d ms ping %s", ms, ok ? "on" : "FAILED");
    }
    void Shutdown()
    {
        if (!s_thread.joinable()) return;
        {
            std::lock_guard lock(s_lock);
            s_running = false;
        }
        s_wake.notify_one();
        s_thread.join(); // sends what still waits
        Log("lag: off, %u packets held back, %u not", s_held.load(), s_passed.load());
    }
}
#endif
