#include "log.hh"
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <share.h>

namespace sdmod
{
    static FILE* gLog;
    static CRITICAL_SECTION gLock;

    void LogOpen(const char* path)
    {
        InitializeCriticalSection(&gLock);
        gLog = _fsopen(path, "w", _SH_DENYNO); // readable while the game runs
    }

    void Log(const char* fmt, ...)
    {
        if (!gLog) return;
        EnterCriticalSection(&gLock);
        SYSTEMTIME t;
        GetLocalTime(&t);
        fprintf(gLog, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        va_list a;
        va_start(a, fmt);
        vfprintf(gLog, fmt, a);
        va_end(a);
        fputc('\n', gLog);
        fflush(gLog);
        LeaveCriticalSection(&gLock);
    }
}
