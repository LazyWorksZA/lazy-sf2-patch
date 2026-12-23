#pragma once
// winmm.dll's view of the netcode DLL's session: "is a multiplayer session live", asked of the DLL's own export.
// See lazy-sf2-recon: issues/netcode-dll/05-split.md (15c-2 work list, item 4).
#include <windows.h>

#include <atomic>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The last answer and when it was taken; any thread (two threads may both ask, which is harmless).</summary>
class SessionLookupCache {
public:
    bool value() const { return value_.load(std::memory_order_acquire); }

private:
    friend bool netdll_session_live_at(const wchar_t*, ULONGLONG, SessionLookupCache&);
    std::atomic<ULONGLONG> at_{0};
    std::atomic<bool> valid_{false};
    std::atomic<bool> value_{false};
};

/// <summary>
/// Calls LazySF2NetSessionLive of the loaded module `module` (a file name): takes a module reference first, calls, lets go. A missing module, a
/// module without the export or a failed call means false. The answer is kept for 250 ms. The release may be the last reference (the DLL's worker
/// can let go meanwhile), so the caller must hold no lock and must not be inside a hook of a loader call.
/// </summary>
bool netdll_session_live_at(const wchar_t* module, ULONGLONG now_ms, SessionLookupCache& cache);

}  // namespace LazyWorks::SF2Patch::hooks
