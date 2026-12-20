// The netcode DLL's own implementation of log::write (declared in src/log.h, so is_expected_build can LOG).
// It appends to its own lazysf2-net.log: lines appended to the proxy's lazysf2.log were overwritten by its handle.
#include "log.h"
#include "netdll_logic.h"

#include <windows.h>

#include <share.h>

#include <cstdarg>
#include <cstdio>
#include <string>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace LazyWorks::SF2Patch::log {

void write(const char* fmt, ...) {
    wchar_t exe[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0) return;
    const std::wstring path = netdll::log_path_for_exe(exe);
    if (path.empty()) return;
    FILE* f = _wfsopen(path.c_str(), L"a", _SH_DENYNO);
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
