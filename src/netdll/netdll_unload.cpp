#include "netdll_unload.h"

#include <tlhelp32.h>

#include <algorithm>

#include "log.h"
#include "net/module_thread.h"

namespace LazyWorks::SF2Patch::netdll {
namespace {

bool has(const Lifecycle::Actions& a, Action x) { return std::find(a.begin(), a.end(), x) != a.end(); }

struct ImageRange {
    const BYTE* base = nullptr;
    size_t size = 0;
};

ImageRange image_range(const void* address) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(address, &mbi, sizeof(mbi)) || !mbi.AllocationBase) return {};
    const auto* base = static_cast<const BYTE*>(mbi.AllocationBase);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    return {base, nt->OptionalHeader.SizeOfImage};
}

BOOL CALLBACK first_window(HWND h, LPARAM p) {
    *reinterpret_cast<HWND*>(p) = h;
    return FALSE;
}

/// <summary>True if another thread of the process executes inside the range (or cannot be looked at: then it counts as busy).</summary>
bool other_thread_in_range(const ImageRange& r) {
    if (!r.base) return true;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;
    const DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
    bool busy = false;
    THREADENTRY32 e{};
    e.dwSize = sizeof(e);
    for (BOOL ok = Thread32First(snap, &e); ok && !busy; ok = Thread32Next(snap, &e)) {
        if (e.th32OwnerProcessID != pid || e.th32ThreadID == self) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, e.th32ThreadID);
        if (!t) { busy = true; break; }
        // Nothing is allocated or logged between the suspend and the resume.
        if (SuspendThread(t) == static_cast<DWORD>(-1)) { busy = true; CloseHandle(t); break; }
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL;
        const bool got = GetThreadContext(t, &c) != 0;
        ResumeThread(t);
        CloseHandle(t);
        if (!got) busy = true;
        else {
            const auto ip = reinterpret_cast<const BYTE*>(static_cast<uintptr_t>(c.Eip));
            busy = ip >= r.base && ip < r.base + r.size;
        }
    }
    CloseHandle(snap);
    return busy;
}

}  // namespace

Unloader::Unloader(HookTable& hooks, HookCounter& counter, const void* module_address)
    : hooks_(hooks), counter_(counter) {
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCWSTR>(module_address), &self_);
}

Phase Unloader::phase() {
    std::lock_guard<std::mutex> g(m_);
    return lc_.phase();
}

bool Unloader::release_pending() {
    std::lock_guard<std::mutex> g(m_);
    return token_;
}

bool Unloader::init_dll() {
    std::lock_guard<std::mutex> g(m_);
    const auto acts = lc_.init_dll(static_cast<int>(counter_.in_flight()));
    if (has(acts, Action::RefuseInit)) {
        LOG("netdll: InitDLL refused: a detour of the earlier visit is still running");
        return false;
    }
    if (has(acts, Action::CancelRelease)) {
        ++generation_;  // a worker still waiting stands down
        hooks_.shutdown();
        if (token_) {
            token_ = false;
            FreeLibrary(self_);  // the game's own reference (this InitDLL) keeps the image mapped
        }
        LOG("netdll: second visit before the deferred unmap: release cancelled, starting clean");
    }
    counter_.set_closing(false);
    hooks_.initialize();
    return true;
}

void Unloader::exit_dll(bool session_live) {
    Lifecycle::Actions acts;
    {
        std::lock_guard<std::mutex> g(m_);
        acts = lc_.exit_dll(session_live);
        if (acts.empty()) return;
        game_thread_ = GetCurrentThreadId();
        ++generation_;
        counter_.set_closing(true);
    }
    run(acts);
}

void Unloader::menu_opened() {
    std::lock_guard<std::mutex> g(m_);
    lc_.menu_opened();
}

void Unloader::menu_closed() {
    Lifecycle::Actions acts;
    {
        std::lock_guard<std::mutex> g(m_);
        acts = lc_.menu_closed();
    }
    run(acts);
}

void Unloader::run(const Lifecycle::Actions& actions) {
    for (Action a : actions) {
        switch (a) {
            case Action::CloseSession: if (steps_.close_session) steps_.close_session(); break;
            case Action::WaitWorkers: if (steps_.wait_workers) steps_.wait_workers(); break;
            case Action::UnregisterNotification:
                if (steps_.unregister_notification) steps_.unregister_notification();
                break;
            case Action::DisableHooks: {
                std::lock_guard<std::mutex> g(m_);
                hooks_.disable_all();
                break;
            }
            case Action::UnmountCat: if (steps_.unmount_cat) steps_.unmount_cat(); break;
            case Action::TakeSelfReference: {
                std::lock_guard<std::mutex> g(m_);
                HMODULE again = nullptr;
                if (!token_ && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                                  reinterpret_cast<LPCWSTR>(self_), &again))
                    token_ = true;
                break;
            }
            case Action::StartReleaseWorker: start_release_worker(); break;
            default: break;  // RemoveHooks, ReleaseSelfReference, CancelRelease, RefuseInit: done under the lock by their callers
        }
    }
}

void Unloader::start_release_worker() {
    unsigned gen;
    DWORD tid;
    {
        std::lock_guard<std::mutex> g(m_);
        gen = generation_;
        tid = game_thread_;
    }
    if (!module_thread::start([this, gen, tid] { release_worker(gen, tid); }))
        LOG("netdll: the release worker did not start; the DLL stays mapped");
}

void Unloader::release_worker(unsigned generation, DWORD game_thread) {
    struct Ops {
        Unloader& u;
        unsigned gen;
        DWORD tid;
        ImageRange range;
        long in_flight() { return u.counter_.in_flight(); }
        unsigned long long entries() { return u.counter_.entries(); }
        bool superseded() {
            std::lock_guard<std::mutex> g(u.m_);
            return u.generation_ != gen || u.lc_.phase() != Phase::Exiting;
        }
        bool process_exiting() { return u.process_exiting_; }
        unsigned long long now_ms() { return GetTickCount64(); }
        void sleep_ms(unsigned ms) { Sleep(ms); }
        bool foreign_thread_in_image() { return other_thread_in_range(range); }
        RoundTrip round_trip() {
            HWND h = nullptr;
            EnumThreadWindows(tid, &first_window, reinterpret_cast<LPARAM>(&h));
            if (!h) return RoundTrip::NoWindow;
            DWORD_PTR result = 0;
            SetLastError(0);
            if (SendMessageTimeoutW(h, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 500, &result)) return RoundTrip::Answered;
            return GetLastError() == ERROR_TIMEOUT || GetLastError() == 0 ? RoundTrip::TimedOut : RoundTrip::Failed;
        }
    } ops{*this, generation, game_thread, image_range(self_)};

    const GateOutcome out = run_release_gate(ops);
    if (out.result == GateResult::Superseded) return;
    if (out.result == GateResult::StayMapped) {
        LOG("netdll: the DLL stays mapped for the rest of the process (%s)", out.why);
        return;
    }
    std::lock_guard<std::mutex> g(m_);
    if (generation_ != generation) return;
    const auto acts = lc_.game_thread_past(static_cast<int>(counter_.in_flight()));
    if (!has(acts, Action::RemoveHooks)) return;
    hooks_.shutdown();
    if (token_) {
        token_ = false;
        FreeLibrary(self_);  // this worker's own reference keeps the image mapped until FreeLibraryAndExitThread
    }
    lc_.released();
    LOG("netdll: hooks removed, the pending reference is released");
}

}  // namespace LazyWorks::SF2Patch::netdll
