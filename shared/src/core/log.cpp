// The client's log: clawz.log in the version's temp folder. At 1 MB it becomes clawz-old.log (replacing the last one).
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <share.h>
#include "paths.h"

void Log(const char* fmt, ...)
{
    static std::mutex m;
    std::lock_guard lock(m);
    wchar_t path[MAX_PATH];
    Paths::Temp(path);
    wcscat_s(path, L"clawz.log");
    FILE* f = _wfsopen(path, L"a", _SH_DENYNO); // shared: a line isn't lost while something reads the log
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    va_list args;
    va_start(args, fmt);
    vfprintf(f, fmt, args);
    va_end(args);
    fputc('\n', f);
    const long size = ftell(f);
    fclose(f);
    if (size < 1024 * 1024) return;
    // Fails while something has the log open: the next line tries again.
    wchar_t old[MAX_PATH];
    Paths::Temp(old);
    wcscat_s(old, L"clawz-old.log");
    MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING);
}
