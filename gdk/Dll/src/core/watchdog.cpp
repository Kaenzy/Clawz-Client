// Freeze diagnostics (see watchdog.h). Each thread is suspended only while its stack is copied into
// fixed buffers (no allocation or logging while suspended: it could hold the heap lock), then resumed;
// formatting and logging happen afterwards. A suspended process (minimised UWP app) also stops this
// thread, so a long gap in its own loop resets the timer instead of reporting a freeze.
#include "watchdog.h"
#include "game.h"
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <cstdio>
#include <thread>

void Log(const char* fmt, ...);
extern std::atomic<bool> g_unload;

namespace
{
    constexpr ULONGLONG kStallMs = 5000, kSecondMs = 15000;
    constexpr int kMaxThreads = 128, kMaxFrames = 256;

    std::atomic<ULONGLONG> s_lastBeat = 0;
    std::atomic<DWORD> s_presentThread = 0;
    // Never destroyed: when the game is closed, Windows has already ended the thread, and destroying a std::thread that
    // was not joined aborts the process (every close of the game was a crash report).
    std::thread& s_thread = *new std::thread;

    struct Stack
    {
        DWORD tid;
        int count;
        DWORD64 frames[kMaxFrames];
    };
    Stack s_stacks[kMaxThreads];

    int WalkContext(CONTEXT ctx, DWORD64* out, int max);
    int Walk(HANDLE thread, DWORD64* out)
    {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(thread, &ctx)) return 0;
        return WalkContext(ctx, out, kMaxFrames);
    }
    int WalkContext(CONTEXT ctx, DWORD64* out, int max)
    {
        int n = 0;
        while (n < max && ctx.Rip)
        {
            out[n++] = ctx.Rip;
            DWORD64 base = 0;
            if (PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr))
            {
                void* handler = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &handler, &frame, nullptr);
            }
            else // leaf function: return address on top of the stack
            {
                if (!ctx.Rsp || IsBadReadPtr(reinterpret_cast<void*>(ctx.Rsp), 8)) break;
                ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
                ctx.Rsp += 8;
            }
        }
        return n;
    }

    void Describe(DWORD64 a, char* out, size_t size)
    {
        static const DWORD64 exe = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
        HMODULE mod = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(a), &mod) || !mod)
        {
            snprintf(out, size, "%llx", a);
            return;
        }
        if (reinterpret_cast<DWORD64>(mod) == exe)
        {
            snprintf(out, size, "exe+%llx", a - exe); // RVA (1.26 is ASLR)
            return;
        }
        char path[MAX_PATH] = "";
        GetModuleFileNameA(mod, path, MAX_PATH);
        const char* name = strrchr(path, 92);
        snprintf(out, size, "%s+%llx", name ? name + 1 : path, a - reinterpret_cast<DWORD64>(mod));
    }

    void Report(ULONGLONG stalledMs)
    {
        const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
        const DWORD64 exe = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
        const auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(exe + reinterpret_cast<IMAGE_DOS_HEADER*>(exe)->e_lfanew);
        const DWORD64 exeEnd = exe + nt->OptionalHeader.SizeOfImage;
        int count = 0;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return;
        THREADENTRY32 te{sizeof te};
        for (BOOL ok = Thread32First(snap, &te); ok && count < kMaxThreads; ok = Thread32Next(snap, &te))
        {
            if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
            HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!t) continue;
            Stack& s = s_stacks[count];
            s.tid = te.th32ThreadID;
            s.count = 0;
            if (SuspendThread(t) != DWORD(-1))
            {
                s.count = Walk(t, s.frames);
                ResumeThread(t);
            }
            CloseHandle(t);
            // Keep threads that are inside game code (idle pool threads only show system frames).
            bool game = s.tid == s_presentThread;
            for (int i = 0; i < s.count && !game; ++i) game = s.frames[i] >= exe && s.frames[i] < exeEnd;
            if (game && s.count) ++count;
        }
        CloseHandle(snap);
        Log("watchdog: no frame for %.1f s, %d threads in game code (present thread %lu)", stalledMs / 1000.0, count, s_presentThread.load());
        for (int i = 0; i < count; ++i)
        {
            // Pool threads waiting on the same queue share one stack: print it once with a count.
            int same = 1;
            bool seen = false;
            for (int j = 0; j < count && !seen; ++j)
            {
                if (j == i || s_stacks[j].count != s_stacks[i].count) continue;
                if (memcmp(s_stacks[j].frames, s_stacks[i].frames, s_stacks[i].count * sizeof(DWORD64))) continue;
                if (j < i) seen = true;
                else ++same;
            }
            if (seen) continue;
            char line[2400];
            int len = snprintf(line, sizeof line, "watchdog: thread %lu%s%s:", s_stacks[i].tid, s_stacks[i].tid == s_presentThread ? " (present)" : "",
                               same > 1 ? " (+ more with the same stack)" : "");
            // Runs of the same frame (deep recursion) are printed once with a count.
            for (int f = 0; f < s_stacks[i].count && len < int(sizeof line) - 64;)
            {
                int run = 1;
                while (f + run < s_stacks[i].count && s_stacks[i].frames[f + run] == s_stacks[i].frames[f]) ++run;
                char a[96];
                Describe(s_stacks[i].frames[f], a, sizeof a);
                len += run > 1 ? snprintf(line + len, sizeof line - len, " %s x%d", a, run) : snprintf(line + len, sizeof line - len, " %s", a);
                f += run;
            }
            Log("%s", line);
        }
    }

    void Run()
    {
        ULONGLONG lastLoop = GetTickCount64();
        int reported = 0; // 0 none, 1 first stack dump, 2 second (still stuck)
        while (!g_unload)
        {
            Sleep(250);
            const ULONGLONG now = GetTickCount64();
            if (now - lastLoop > 2000) s_lastBeat = now; // the whole process was suspended
            lastLoop = now;
            const ULONGLONG beat = s_lastBeat;
            if (!beat) continue; // no frame yet
            const ULONGLONG stalled = now > beat ? now - beat : 0;
            if (stalled < kStallMs)
            {
                if (reported) Log("watchdog: frames resumed");
                reported = 0;
                continue;
            }
            if (reported == 0 || (reported == 1 && stalled >= kSecondMs))
            {
                Report(stalled);
                ++reported;
            }
        }
    }
}

namespace
{
    // Crashes: access violations etc. raised in our DLL are logged with the stack (module+offset; map with
    // bin\Clawz126*.map). First chance; faults inside Game::Read are expected and left out.
    std::atomic<int> s_crashLogs = 0;
    bool InGuardedRead(DWORD64 address)
    {
        DWORD64 base = 0, readBase = 0;
        const auto* f = RtlLookupFunctionEntry(address, &base, nullptr);
        static const auto read = reinterpret_cast<DWORD64>(static_cast<bool (*)(const void*, void*, size_t)>(&Game::Read));
        const auto* r = RtlLookupFunctionEntry(read, &readBase, nullptr);
        return f && r && base == readBase && f->BeginAddress == r->BeginAddress;
    }
    LONG CALLBACK OnException(EXCEPTION_POINTERS* e)
    {
        const DWORD code = e->ExceptionRecord->ExceptionCode;
        if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
            code != EXCEPTION_STACK_OVERFLOW)
            return EXCEPTION_CONTINUE_SEARCH;
        HMODULE self = nullptr, at = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&OnException), &self);
        DWORD64 frames[24];
        const int n = WalkContext(*e->ContextRecord, frames, 24);
        for (int i = 0; i < n && i < 3; ++i) // memcpy, then Read
            if (InGuardedRead(frames[i])) return EXCEPTION_CONTINUE_SEARCH;
        bool ours = false;
        for (int i = 0; i < n && !ours; ++i)
            ours = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      reinterpret_cast<LPCWSTR>(frames[i]), &at) && at == self;
        if (!ours || s_crashLogs++ >= 8) return EXCEPTION_CONTINUE_SEARCH;
        char line[2048];
        int len = snprintf(line, sizeof line, "crash: code %08lX at", code);
        for (int i = 0; i < n && len < (int)sizeof line - 64; ++i)
        {
            char d[96];
            Describe(frames[i], d, sizeof d);
            len += snprintf(line + len, sizeof line - len, " %s", d);
        }
        Log("%s", line);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    void* s_veh = nullptr;
}

namespace Watchdog
{
    void Start()
    {
        if (!s_veh) s_veh = AddVectoredExceptionHandler(1, OnException);
        s_thread = std::thread(Run);
    }

    void Beat()
    {
        s_lastBeat = GetTickCount64();
        s_presentThread = GetCurrentThreadId();
    }

    void Shutdown()
    {
        if (s_veh) RemoveVectoredExceptionHandler(s_veh), s_veh = nullptr;
        if (s_thread.joinable()) s_thread.join();
    }
}
