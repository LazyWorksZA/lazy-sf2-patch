// Satisfies ENet's winmm imports from a DLL that must not import winmm (winmm.dll itself, and the netcode DLL).
// The import slots forward to the system winmm that enet_shim::real_winmm() names; /ALTERNATENAME keeps the tests unaffected.
#include <windows.h>

#include <atomic>

#include "net/enet_winmm_shim.h"

namespace {

using TimeGetTime_t = DWORD(WINAPI*)();
using TimePeriod_t = UINT(WINAPI*)(UINT);

struct Resolved {
    TimeGetTime_t get = nullptr;
    TimePeriod_t begin = nullptr, end = nullptr;
};
Resolved g_fns;
std::atomic<bool> g_resolved{false};

template <typename Fn>
Fn real_fn(const char* name) {
    const HMODULE real = LazyWorks::SF2Patch::enet_shim::real_winmm();
    return real ? reinterpret_cast<Fn>(GetProcAddress(real, name)) : nullptr;
}

/// <summary>Looked up on the first call, from any thread (two threads write the same values). forget_real_winmm() starts over.</summary>
const Resolved& fns() {
    if (!g_resolved.load(std::memory_order_acquire)) {
        g_fns.get = real_fn<TimeGetTime_t>("timeGetTime");  // proxy::init() ran long before ENet
        g_fns.begin = real_fn<TimePeriod_t>("timeBeginPeriod");
        g_fns.end = real_fn<TimePeriod_t>("timeEndPeriod");
        g_resolved.store(true, std::memory_order_release);
    }
    return g_fns;
}

DWORD fallback_ms() {
    LARGE_INTEGER f{}, c{};
    if (!QueryPerformanceFrequency(&f) || !QueryPerformanceCounter(&c)) return static_cast<DWORD>(GetTickCount64());
    return LazyWorks::SF2Patch::enet_shim::ms_from_qpc(f.QuadPart, c.QuadPart);
}

DWORD WINAPI shim_timeGetTime() {
    const Resolved& r = fns();
    return r.get ? r.get() : fallback_ms();
}
UINT WINAPI shim_timeBeginPeriod(UINT ms) {
    const Resolved& r = fns();
    return r.begin ? r.begin(ms) : 0u;  // 0 is TIMERR_NOERROR
}
UINT WINAPI shim_timeEndPeriod(UINT ms) {
    const Resolved& r = fns();
    return r.end ? r.end(ms) : 0u;
}

}  // namespace

namespace LazyWorks::SF2Patch::enet_shim {
void forget_real_winmm() { g_resolved.store(false, std::memory_order_release); }
}  // namespace LazyWorks::SF2Patch::enet_shim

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
