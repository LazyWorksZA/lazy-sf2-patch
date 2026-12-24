#pragma once
// Hook records, the in-flight guard and the module-load handler registry of the netcode DLL. No game names: the callers
// give module names, bases and targets. MinHook sits behind HookBackend so tests can record the calls.
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace LazyWorks::SF2Patch::netdll {

/// <summary>What a recorded hook target is now.</summary>
enum class TargetState { SameBase, OtherBase, Freed };

/// <summary>Compares the base recorded at hook time with the base the module has now (null when it is not loaded).</summary>
constexpr TargetState classify_target(const void* recorded_base, const void* current_base) {
    if (!current_base) return TargetState::Freed;
    return current_base == recorded_base ? TargetState::SameBase : TargetState::OtherBase;
}

/// <summary>Only a target in the same image may be written to: MinHook writes to the target when it disables or removes a hook.</summary>
constexpr bool may_touch(TargetState s) { return s == TargetState::SameBase; }

/// <summary>True if base is still a loaded module whose file name ends with file (for example L"\\MenuSystem.dll").</summary>
bool still_module(HMODULE base, const wchar_t* file);

/// <summary>The hook library as the table uses it. Every call returns true on success.</summary>
class HookBackend {
public:
    virtual ~HookBackend() = default;
    virtual bool initialize() = 0;
    virtual bool uninitialize() = 0;
    virtual bool create(void* target, void* detour, void** original) = 0;
    virtual bool enable(void* target) = 0;
    virtual bool disable(void* target) = 0;
    /// <summary>
    /// Disables all targets with one suspension of the other threads (queue each, apply once). A target the queue refuses is added to
    /// refused and the others go on. Returns false when the apply failed: then none of them may be taken as disabled.
    /// </summary>
    virtual bool disable_many(const std::vector<void*>& targets, std::vector<void*>& refused) = 0;
    virtual bool remove(void* target) = 0;
    /// <summary>The library's own text for the result of its last call ("MH_OK", "MH_ERROR_ALREADY_CREATED"). Valid until the next call.</summary>
    virtual const char* last_status() const { return "MH_ERROR_UNKNOWN"; }
};

/// <summary>Whether a hook was made, and the library's own words for a caller that logs it itself.</summary>
struct HookResult {
    bool ok;
    const char* status;
};

/// <summary>How a handler came to see a module: the load notification (inside the loader lock) or the scan in InitDLL.</summary>
enum class LoadOrigin { Notification, Scan };

/// <summary>"netdll: hook <what> at 1D782DE0: ok", with " (<note>)" when note is not null: the line of a hook that was made.</summary>
inline std::string hook_ok_line(const char* what, const void* target, const char* note) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), " at %p: ok", target);
    std::string line = std::string("netdll: hook ") + what + buf;
    if (note) line += std::string(" (") + note + ")";
    return line;
}

/// <summary>"netdll: 7 hooks off in 60 ms (0 stale)": the line of the batch disable at exit.</summary>
inline std::string hooks_off_line(size_t disabled, unsigned long long ms, size_t stale) {
    return "netdll: " + std::to_string(disabled) + " hooks off in " + std::to_string(ms) + " ms (" + std::to_string(stale) + " stale)";
}

/// <summary>MinHook (netdll_minhook.cpp). One MinHook instance per DLL.</summary>
HookBackend& minhook_backend();

struct HookRecord {
    std::wstring module;    // module the target lives in; empty for a target outside any game image
    const void* base;       // that module's base when the hook was made
    void* target;
    bool enabled;
};

/// <summary>Resolves a module name to its current base; null when it is not loaded.</summary>
using BaseResolver = std::function<const void*(const std::wstring&)>;
/// <summary>The real resolver: GetModuleHandleW.</summary>
const void* loaded_base_of(const std::wstring& module);

/// <summary>
/// Every hook the DLL made, with the module and base it was made in. Disable, remove and uninitialise act only on
/// targets whose module still has the same base. The record of an image that is gone or moved is kept without a write, because
/// MinHook still has its entry (marked enabled): a module back at the same base replaces it on the next add.
///
/// Lock order (a hook is made inside the module-load notification, which holds the loader lock; MinHook suspends other
/// threads while it hooks): loader lock, then the handler mutex of netdll_main.cpp, then the unloader's mutex, then this
/// table's lock. Under this table's lock nothing may be called that takes the loader lock: no GetModuleHandle, GetModuleFileName,
/// LoadLibrary, FreeLibrary or CreateThread. Modules are therefore looked up before the lock is taken (resolve_modules), and the
/// backend and the log are the only calls made under it. A thread that holds the table's lock never waits for the loader lock,
/// so the notification thread (loader lock, then table lock) cannot deadlock with it, and a thread MinHook suspends can only be
/// one that is waiting for this lock or is outside it.
/// disable_many (MH_ApplyQueued) is one more backend call under the lock: it allocates its thread list before it suspends any thread, so it follows the same rule.
/// </summary>
class HookTable {
public:
    HookTable(HookBackend& backend, BaseResolver resolver) : backend_(backend), resolver_(std::move(resolver)) {}

    bool initialize();
    /// <summary>
    /// Creates and enables a hook and records it. module empty: the target is not in a game image and is always touched.
    /// A record of the same target is removed first (the module was loaded again at the same base).
    /// note, when given, ends the success line in brackets.
    /// </summary>
    bool add(const std::wstring& module, const void* base, void* target, void* detour, void** original, const char* what,
             const char* note = nullptr);
    /// <summary>Like add, but logs nothing and gives the library's status text (the caller logs the outcome).</summary>
    HookResult add_quiet(const std::wstring& module, const void* base, void* target, void* detour, void** original);
    /// <summary>
    /// Removes a hook left by an earlier image or call. base is the base the hook was made in; the hook is written to only
    /// if the module is still loaded at that base. A stale record stays, without a write; no record: nothing happens, silently.
    /// </summary>
    void remove(const std::wstring& module, const void* base, void* target);
    /// <summary>
    /// Disables the hooks whose image is still the same one, all in one go (one suspension of the other threads), and logs
    /// how many and how long. Returns how many are stale (not touched): records of images that are gone or moved, including those kept
    /// from earlier visits; the same number is in the log line.
    /// </summary>
    size_t disable_all();
    /// <summary>
    /// Removes the hooks of images that are still the same, keeps the records of the others (see above), and uninitialises the library
    /// only when no stale record is left (the library would write to the stale targets while it uninitialises).
    /// Returns the number of stale records kept. A later add of a target with a kept record at the same module and base replaces it;
    /// the records are one per target, so they do not grow over visits. A kept record's address that another module now holds
    /// is refused by add (MinHook has no call that drops an enabled entry without writing to its target).
    /// </summary>
    size_t shutdown();
    size_t size() const;

private:
    using Bases = std::map<std::wstring, const void*>;
    HookResult add_impl(const std::wstring& module, const void* base, void* target, void* detour, void** original,
                        const char* what, const char* note);
    bool initialize_locked();
    /// <summary>Calls act under the lock with the current bases of every recorded module; the lookups are made with the lock released.</summary>
    template <class Act>
    void with_bases(Act&& act);
    /// <summary>Disables the enabled, touchable records through the backend in one call, one by one if that fails. Returns how many went off. Under the lock.</summary>
    size_t disable_batch(const Bases& bases, size_t& stale);
    static TargetState state_of(const HookRecord& r, const Bases& bases);

    HookBackend& backend_;
    BaseResolver resolver_;
    mutable std::mutex lock_;
    std::vector<HookRecord> records_;
    bool initialized_ = false;
};

/// <summary>
/// The number of detour frames in flight and of detour entries so far, plus the closing flag. A detour makes a HookGuard
/// first; with closing() set it calls the original at once.
/// </summary>
class HookCounter {
public:
    void enter() {
        entries_.fetch_add(1, std::memory_order_seq_cst);
        in_flight_.fetch_add(1, std::memory_order_seq_cst);
    }
    void leave() { in_flight_.fetch_sub(1, std::memory_order_seq_cst); }
    long in_flight() const { return in_flight_.load(std::memory_order_seq_cst); }
    unsigned long long entries() const { return entries_.load(std::memory_order_seq_cst); }
    bool closing() const { return closing_.load(std::memory_order_relaxed); }
    void set_closing(bool v) { closing_.store(v, std::memory_order_relaxed); }

private:
    std::atomic<long> in_flight_{0};
    std::atomic<unsigned long long> entries_{0};
    std::atomic<bool> closing_{false};
};

/// <summary>RAII: one detour frame in flight. The count drops when the destructor has run, so a frame that has returned is not counted.</summary>
class HookGuard {
public:
    explicit HookGuard(HookCounter& c) : c_(c) { c_.enter(); }
    ~HookGuard() { c_.leave(); }
    HookGuard(const HookGuard&) = delete;
    HookGuard& operator=(const HookGuard&) = delete;
    bool closing() const { return c_.closing(); }

private:
    HookCounter& c_;
};

/// <summary>
/// The multiplayer files' DetourGuard in the netcode DLL (hooks/mp_hooks.h): a HookGuard on that DLL's one counter, so the
/// unload rule sees every entry and the closing flag is the one ExitDLL sets. C is the DLL's counter (netdll_internal.h).
/// </summary>
template <HookCounter& C>
class CounterDetourGuard {
public:
    bool closing() const { return guard_.closing(); }

private:
    HookGuard guard_{C};
};

/// <summary>Handlers called when a module with a given file name is loaded; names compare without case, folders ignored.</summary>
class ModuleHandlers {
public:
    using Handler = std::function<void(HMODULE)>;
    using OriginHandler = std::function<void(HMODULE, LoadOrigin)>;
    void add(const std::wstring& name, Handler fn);
    /// <summary>Like add, for a handler that needs to know whether the notification or the scan found the module.</summary>
    void add_with_origin(const std::wstring& name, OriginHandler fn);
    /// <summary>Calls every handler for name (a file name or a path). Returns how many ran.</summary>
    size_t on_loaded(const std::wstring& name, HMODULE base) const;
    /// <summary>Calls the handlers of every name whose module is loaded now (the modules loaded before InitDLL). Returns how many ran.</summary>
    size_t scan(const BaseResolver& resolver) const;
    void clear() { entries_.clear(); }
    size_t size() const { return entries_.size(); }

private:
    struct Entry { std::wstring name; OriginHandler fn; };
    std::vector<Entry> entries_;
};

}  // namespace LazyWorks::SF2Patch::netdll
