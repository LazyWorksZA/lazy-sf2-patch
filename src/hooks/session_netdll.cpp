#include "hooks/session_netdll.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {
constexpr ULONGLONG kKeepMs = 250;
using LiveFn = int(__cdecl*)();

/// <summary>The call alone in a function, so the exception handler holds no C++ objects.</summary>
bool call_live(LiveFn fn) {
    __try {
        return fn() != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}  // namespace

bool netdll_session_live_at(const wchar_t* module, ULONGLONG now_ms, SessionLookupCache& cache) {
    if (cache.valid_.load(std::memory_order_acquire) && now_ms - cache.at_.load(std::memory_order_relaxed) < kKeepMs)
        return cache.value_.load(std::memory_order_relaxed);
    bool live = false;
    HMODULE m = nullptr;
    if (module && GetModuleHandleExW(0, module, &m) && m) {  // flags 0: a reference is taken
        if (auto fn = reinterpret_cast<LiveFn>(GetProcAddress(m, "LazySF2NetSessionLive"))) live = call_live(fn);
        FreeLibrary(m);
    }
    cache.value_.store(live, std::memory_order_relaxed);
    cache.at_.store(now_ms, std::memory_order_relaxed);
    cache.valid_.store(true, std::memory_order_release);
    return live;
}

}  // namespace LazyWorks::SF2Patch::hooks
