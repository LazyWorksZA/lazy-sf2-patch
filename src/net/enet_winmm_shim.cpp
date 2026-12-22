// Satisfies ENet's winmm imports from a DLL that must not import winmm (winmm.dll itself, and the netcode DLL).
// The import slots forward to the system winmm that enet_shim::real_winmm() names; /ALTERNATENAME keeps the tests unaffected.
#include <windows.h>

#include "net/enet_winmm_shim.h"

namespace {

using TimeGetTime_t = DWORD(WINAPI*)();
using TimePeriod_t = UINT(WINAPI*)(UINT);

template <typename Fn>
Fn real_fn(const char* name) {
    const HMODULE real = LazyWorks::SF2Patch::enet_shim::real_winmm();
    return real ? reinterpret_cast<Fn>(GetProcAddress(real, name)) : nullptr;
}

DWORD fallback_ms() {
    LARGE_INTEGER f{}, c{};
    if (!QueryPerformanceFrequency(&f) || !QueryPerformanceCounter(&c)) return static_cast<DWORD>(GetTickCount64());
    return LazyWorks::SF2Patch::enet_shim::ms_from_qpc(f.QuadPart, c.QuadPart);
}

DWORD WINAPI shim_timeGetTime() {
    static const TimeGetTime_t fn = real_fn<TimeGetTime_t>("timeGetTime");  // proxy::init() ran long before ENet
    return fn ? fn() : fallback_ms();
}
UINT WINAPI shim_timeBeginPeriod(UINT ms) {
    static const TimePeriod_t fn = real_fn<TimePeriod_t>("timeBeginPeriod");
    return fn ? fn(ms) : 0u;  // 0 is TIMERR_NOERROR
}
UINT WINAPI shim_timeEndPeriod(UINT ms) {
    static const TimePeriod_t fn = real_fn<TimePeriod_t>("timeEndPeriod");
    return fn ? fn(ms) : 0u;
}

}  // namespace

extern "C" {
// The slots hold function addresses (constant-initialised, so there is no start-up order to depend on).
void* lazysf2_imp_timeGetTime = reinterpret_cast<void*>(&shim_timeGetTime);
void* lazysf2_imp_timeBeginPeriod = reinterpret_cast<void*>(&shim_timeBeginPeriod);
void* lazysf2_imp_timeEndPeriod = reinterpret_cast<void*>(&shim_timeEndPeriod);
}

// x86 decorates a C name with a leading underscore, so these are _lazysf2_imp_* on the right-hand side.
#pragma comment(linker, "/ALTERNATENAME:__imp__timeGetTime@0=_lazysf2_imp_timeGetTime")
#pragma comment(linker, "/ALTERNATENAME:__imp__timeBeginPeriod@4=_lazysf2_imp_timeBeginPeriod")
#pragma comment(linker, "/ALTERNATENAME:__imp__timeEndPeriod@4=_lazysf2_imp_timeEndPeriod")
