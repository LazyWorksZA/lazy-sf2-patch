#pragma once
// The netcode DLL's unload rules as pure logic: events in, ordered actions out. No Windows, no game names.
// The rules and their reasons: lazy-sf2-recon issues/netcode-dll/05-split.md, sections 4 and 12.
#include <cstdint>
#include <vector>

namespace LazyWorks::SF2Patch::netdll {

enum class Action {
    CloseSession,            // a live session is closed first (joins; never the loader-lock path)
    WaitWorkers,             // bounded wait for the DLL's own workers (tidiness only: workers hold their own reference)
    UnregisterNotification,  // the module-load notification
    DisableHooks,            // at once; the detours then pass through
    UnmountCat,              // on the game thread
    TakeSelfReference,       // the pending reference that keeps the image mapped past the game's FreeLibrary
    StartReleaseWorker,      // a worker that runs the release rule (run_release_gate)
    RemoveHooks,             // the worker only: removes the hooks that are still ours and uninitialises the hook library
    ReleaseSelfReference,    // the worker only: drops the pending reference
    CancelRelease,           // InitDLL while a release is pending: remove the stale hooks, drop the pending reference
    RefuseInit,              // InitDLL while a detour frame of the old visit is still on a stack: stay pass-through
};

enum class Phase { Idle, Running, Exiting, Releasing };

/// <summary>
/// Lifecycle of one DLL image. The removal and the unmap are deferred until three things hold: no detour frame is on a
/// stack, no menu code is open, and the game thread has been seen past the ExitDLL call. The caller runs the actions
/// in the order given and feeds back what it observes; the machine does not count anything itself.
/// </summary>
class Lifecycle {
public:
    using Actions = std::vector<Action>;

    Phase phase() const { return phase_; }
    int menus() const { return menus_; }

    /// <summary>InitDLL. in_flight is the number of detour frames on stacks now.</summary>
    Actions init_dll(int in_flight) {
        Actions a;
        switch (phase_) {
            case Phase::Idle: phase_ = Phase::Running; break;
            case Phase::Running: break;  // a second InitDLL without an ExitDLL changes nothing
            case Phase::Exiting:
            case Phase::Releasing:
                // Same image, old state (the game loaded it again before the deferred unmap ran).
                if (in_flight > 0) { a.push_back(Action::RefuseInit); break; }
                a.push_back(Action::CancelRelease);
                phase_ = Phase::Running;
                unmount_pending_ = false;
                break;
        }
        return a;
    }

    /// <summary>ExitDLL. A second one, or one without an InitDLL, does nothing.</summary>
    Actions exit_dll(bool session_live) {
        Actions a;
        if (phase_ != Phase::Running) return a;
        phase_ = Phase::Exiting;
        if (session_live) a.push_back(Action::CloseSession);
        a.push_back(Action::WaitWorkers);
        a.push_back(Action::UnregisterNotification);
        a.push_back(Action::DisableHooks);
        if (menus_ == 0) a.push_back(Action::UnmountCat);
        else unmount_pending_ = true;
        a.push_back(Action::TakeSelfReference);
        if (menus_ == 0) a.push_back(Action::StartReleaseWorker);
        return a;
    }

    /// <summary>A menu screen of this DLL was opened (InitMenuCode).</summary>
    Actions menu_opened() {
        ++menus_;
        return {};
    }

    /// <summary>A menu screen was closed (ExitMenuCode). The last one after ExitDLL lets the removal go on.</summary>
    Actions menu_closed() {
        Actions a;
        if (menus_ == 0) return a;
        if (--menus_ != 0 || phase_ != Phase::Exiting) return a;
        if (unmount_pending_) {
            a.push_back(Action::UnmountCat);
            unmount_pending_ = false;
        }
        a.push_back(Action::StartReleaseWorker);
        return a;
    }

    /// <summary>
    /// The release worker saw the game thread past the ExitDLL call (a message round trip was answered) and read the
    /// in-flight count again just now. Only with no frame in flight and no menu open does it go on, once.
    /// </summary>
    Actions game_thread_past(int in_flight) {
        Actions a;
        if (phase_ != Phase::Exiting || menus_ != 0 || in_flight != 0) return a;
        phase_ = Phase::Releasing;
        a.push_back(Action::RemoveHooks);
        a.push_back(Action::ReleaseSelfReference);
        return a;
    }

    /// <summary>The worker finished RemoveHooks and ReleaseSelfReference.</summary>
    void released() {
        if (phase_ == Phase::Releasing) phase_ = Phase::Idle;
    }

private:
    Phase phase_ = Phase::Idle;
    int menus_ = 0;
    bool unmount_pending_ = false;
};

enum class RoundTrip { Answered, NoWindow, TimedOut, Failed };
enum class GateResult { Proceed, StayMapped, Superseded };

struct GateOutcome {
    GateResult result = GateResult::StayMapped;
    const char* why = "";  // for the log line when the DLL stays mapped
};

/// <summary>
/// The release rule, as one loop. Ops (a fake in tests, the real one in netdll_unload.cpp) must give:
/// in_flight(), entries() (detour entries ever made), round_trip() (a message to a window of the game thread; answered
/// only when that thread pumps messages, so it has left the ExitDLL call and any detour), foreign_thread_in_image()
/// (another thread's instruction pointer is inside the image), superseded() (InitDLL cancelled the release),
/// process_exiting(), now_ms(), sleep_ms().
///
/// Proceed means: the count was zero, the round trip was answered, the count is still zero, no detour was entered in
/// between and no other thread executes in the image. The caller then asks the machine (game_thread_past) under its
/// lock. Anything doubtful ends in StayMapped (never an unmap on a timeout) or tries again until the budget is gone.
/// </summary>
template <class Ops>
GateOutcome run_release_gate(Ops& ops, std::uint32_t budget_ms = 10000) {
    const std::uint64_t start = ops.now_ms();
    for (;;) {
        if (ops.superseded()) return {GateResult::Superseded, "InitDLL ran again"};
        if (ops.process_exiting()) return {GateResult::StayMapped, "process is exiting"};
        if (ops.now_ms() - start > budget_ms) return {GateResult::StayMapped, "timeout"};
        if (ops.in_flight() != 0) { ops.sleep_ms(2); continue; }
        const auto entries = ops.entries();
        switch (ops.round_trip()) {
            case RoundTrip::Answered: break;
            case RoundTrip::NoWindow: return {GateResult::StayMapped, "no window of the game thread to ask"};
            case RoundTrip::TimedOut:
            case RoundTrip::Failed: ops.sleep_ms(50); continue;
        }
        if (ops.in_flight() != 0 || ops.entries() != entries) continue;  // a detour ran in between
        if (ops.foreign_thread_in_image()) { ops.sleep_ms(2); continue; }
        return {GateResult::Proceed, ""};
    }
}

}  // namespace LazyWorks::SF2Patch::netdll
