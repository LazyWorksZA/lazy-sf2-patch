#pragma once
// A worker thread that keeps its own DLL mapped. The reference is taken before the thread starts and dropped with
// FreeLibraryAndExitThread, so the code of the work, of its destructors and of the thread procedure stays mapped
// until the thread is gone, whatever the game does with the DLL meanwhile.
#include <windows.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <new>
#include <utility>

namespace LazyWorks::SF2Patch::module_thread {

/// <summary>The system calls, replaceable so a test can make the thread fail to start and count the references.</summary>
struct Ops {
    bool (*take_module)(HMODULE* out);                     // a new reference to this image
    void (*drop_module)(HMODULE m);                        // FreeLibrary
    bool (*start)(LPTHREAD_START_ROUTINE proc, void* arg);  // CreateThread, handle closed
};

namespace detail {

inline void anchor() {}  // an address inside this image
inline std::atomic<int> g_running{0};  // jobs started and not yet finished in this image

struct Job {
    HMODULE module;
    std::function<void()> work;
};

/// <summary>The work and the destruction of its captures happen here, which has returned before the thread exits: FreeLibraryAndExitThread skips the destructors of the frame it is called from.</summary>
__declspec(noinline) inline void run_job(Job* j) {
    std::function<void()> work = std::move(j->work);
    work();
    work = nullptr;  // the captures are destroyed here, before the job counts as finished
    g_running.fetch_sub(1, std::memory_order_release);
}

inline DWORD WINAPI thread_proc(void* arg) {
    Job* j = static_cast<Job*>(arg);
    const HMODULE m = j->module;
    run_job(j);
    delete j;
    FreeLibraryAndExitThread(m, 0);
}

inline bool real_take(HMODULE* out) {
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&anchor), out) != 0;
}
inline void real_drop(HMODULE m) { FreeLibrary(m); }
inline bool real_start(LPTHREAD_START_ROUTINE proc, void* arg) {
    HANDLE t = CreateThread(nullptr, 0, proc, arg, 0, nullptr);
    if (!t) return false;
    CloseHandle(t);
    return true;
}

}  // namespace detail

inline const Ops& real_ops() {
    static const Ops ops{&detail::real_take, &detail::real_drop, &detail::real_start};
    return ops;
}

/// <summary>The jobs of this image that have not finished yet (their threads may still be leaving).</summary>
inline int running() { return detail::g_running.load(std::memory_order_acquire); }

/// <summary>Waits until no job of this image is running, at most max_ms. True if none is left. Tidiness only: every job holds its own reference.</summary>
inline bool wait_idle(unsigned max_ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    while (running() > 0) {
        if (std::chrono::steady_clock::now() >= until) return false;
        Sleep(2);
    }
    return true;
}

/// <summary>
/// Runs work on a new thread that holds its own reference to this DLL. Returns false, with the reference dropped and the
/// work not run, if the reference or the thread could not be made.
/// </summary>
inline bool start(std::function<void()> work, const Ops& ops = real_ops()) {
    HMODULE m = nullptr;
    if (!ops.take_module(&m)) return false;
    detail::Job* job = new (std::nothrow) detail::Job{m, std::move(work)};
    if (!job) {
        ops.drop_module(m);
        return false;
    }
    detail::g_running.fetch_add(1, std::memory_order_relaxed);
    if (!ops.start(&detail::thread_proc, job)) {
        detail::g_running.fetch_sub(1, std::memory_order_relaxed);
        delete job;
        ops.drop_module(m);
        return false;
    }
    return true;
}

}  // namespace LazyWorks::SF2Patch::module_thread
