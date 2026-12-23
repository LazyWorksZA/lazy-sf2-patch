#pragma once
// Runs the netcode DLL's lifecycle (netdll_lifecycle.h) against the real system: the hook table, the in-flight counter,
// the pending self-reference and the release worker. No game names.
//
// The release rule (05-split.md section 12): the worker, which holds its own module reference, waits until no detour
// frame is in flight, sends WM_NULL to a window of the game thread (answered only when that thread pumps messages,
// so it has left ExitDLL and every detour), checks that the count is still zero, that no detour was entered meanwhile
// and that no other thread executes inside the image. Only then does it remove the hooks, uninitialise the hook
// library and drop the pending reference. It never unmaps on a timeout: if anything stays doubtful the image stays mapped.
#include <windows.h>

#include <functional>
#include <mutex>

#include "netdll_lifecycle.h"
#include "netdll_modules.h"

namespace LazyWorks::SF2Patch::netdll {

/// <summary>What the DLL does for the actions that need its own state. Each may be empty.</summary>
struct UnloadSteps {
    std::function<void()> close_session;           // joins; never the loader-lock path
    std::function<void()> wait_workers;            // bounded
    std::function<void()> unregister_notification;
    std::function<void()> unmount_cat;             // game thread
};

class Unloader {
public:
    /// <summary>module_address: any address inside the image (its reference is the one taken and released).</summary>
    Unloader(HookTable& hooks, HookCounter& counter, const void* module_address);

    void set_steps(UnloadSteps steps) { steps_ = std::move(steps); }

    /// <summary>InitDLL. False: refused, a detour frame of the earlier visit is still on a stack; stay pass-through.</summary>
    bool init_dll();
    /// <summary>ExitDLL, on the game thread. Disables the hooks at once; the removal and the unmap come later.</summary>
    void exit_dll(bool session_live);
    void menu_opened();
    void menu_closed();

    Phase phase();
    bool release_pending();  // the self-reference is held
    bool process_exiting() const { return process_exiting_; }
    /// <summary>DllMain(DLL_PROCESS_DETACH) with a non-null reserved: the process is ending, the worker leaves everything alone.</summary>
    void note_process_exit() { process_exiting_ = true; }

private:
    void run(const Lifecycle::Actions& actions);
    void start_release_worker();
    void release_worker(unsigned generation, DWORD game_thread);

    HookTable& hooks_;
    HookCounter& counter_;
    HMODULE self_ = nullptr;
    UnloadSteps steps_;
    std::mutex m_;
    Lifecycle lc_;
    bool token_ = false;     // the pending self-reference is held (under m_)
    unsigned generation_ = 0;  // bumped by each ExitDLL, so a worker of an earlier exit stands down
    DWORD game_thread_ = 0;
    volatile bool process_exiting_ = false;
};

/// <summary>
/// The shape of the InitDLL export. No guard is held while init_dll() runs: the export's own frame would count as in flight,
/// and a second visit (InitDLL again before the deferred unmap) would always be refused. The guard covers the rest of the call.
/// </summary>
template <class Body>
bool run_init_export(Unloader& unloader, HookCounter& counter, Body&& body) {
    if (!unloader.init_dll()) return false;
    HookGuard guard(counter);
    body();
    return true;
}

/// <summary>The shape of ExitDLL and of every other export: a guard for the whole call.</summary>
template <class Body>
void run_guarded_export(HookCounter& counter, Body&& body) {
    HookGuard guard(counter);
    body();
}

}  // namespace LazyWorks::SF2Patch::netdll
