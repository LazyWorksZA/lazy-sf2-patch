// The netcode DLL's own implementation of log::write (declared in src/log.h, so is_expected_build can LOG).
// It appends to the same lazysf2.log as the winmm proxy; the proxy truncates it at start, this DLL never does.
// Open question for ticket 05: both modules write one file through separate handles (no shared lock).
#include "log.h"

#include <windows.h>

#include <share.h>

#include <cstdarg>
#include <cstdio>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace LazyWorks::SF2Patch::log {

void write(const char* fmt, ...) {
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    // The game folder is the exe's folder, not this DLL's (which may sit in a subfolder).
    wchar_t exe[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0) return;
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (!slash) return;
    wcscpy_s(slash + 1, static_cast<size_t>(exe + MAX_PATH - (slash + 1)), L"lazysf2.log");
    FILE* f = _wfsopen(exe, L"a", _SH_DENYNO);
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(f, "%02u:%02u:%02u.%03u [%5lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId());
    va_list args;
    va_start(args, fmt);
    std::vfprintf(f, fmt, args);
    va_end(args);
    std::fputc('\n', f);
    std::fclose(f);
}

}  // namespace LazyWorks::SF2Patch::log
