#include "netdll_modules.h"

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <string>

#include "log.h"

namespace LazyWorks::SF2Patch::netdll {
namespace {

std::wstring file_part_lower(const std::wstring& name) {
    const size_t slash = name.find_last_of(L"\\/");
    std::wstring f = slash == std::wstring::npos ? name : name.substr(slash + 1);
    for (auto& c : f) c = static_cast<wchar_t>(std::towlower(c));
    return f;
}

}  // namespace

bool still_module(HMODULE base, const wchar_t* file) {
    if (!base || !file) return false;
    HMODULE h = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(base), &h) ||
        h != base)
        return false;
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(base, path, MAX_PATH);
    const DWORD len = static_cast<DWORD>(wcslen(file));
    return n >= len && n < MAX_PATH &&
           CompareStringOrdinal(path + n - len, static_cast<int>(len), file, static_cast<int>(len), TRUE) == CSTR_EQUAL;
}

const void* loaded_base_of(const std::wstring& module) {
    return module.empty() ? nullptr : static_cast<const void*>(GetModuleHandleW(module.c_str()));
}

TargetState HookTable::state_of(const HookRecord& r, const Bases& bases) {
    if (r.module.empty()) return TargetState::SameBase;
    const auto it = bases.find(r.module);
    return classify_target(r.base, it == bases.end() ? nullptr : it->second);
}

template <class Act>
void HookTable::with_bases(Act&& act) {
    Bases bases;
    for (;;) {
        std::vector<std::wstring> missing;
        {
            std::lock_guard<std::mutex> g(lock_);
            for (const auto& r : records_)
                if (!r.module.empty() && bases.find(r.module) == bases.end()) missing.push_back(r.module);
            if (missing.empty()) {
                act(bases);
                return;
            }
        }
        for (const auto& m : missing) bases[m] = resolver_(m);  // the lock is not held: the lookup takes the loader lock
    }
}

bool HookTable::initialize_locked() {
    if (initialized_) return true;
    initialized_ = backend_.initialize();
    if (!initialized_) LOG("netdll: hook library did not initialise");
    return initialized_;
}

bool HookTable::initialize() {
    std::lock_guard<std::mutex> g(lock_);
    return initialize_locked();
}

size_t HookTable::size() const {
    std::lock_guard<std::mutex> g(lock_);
    return records_.size();
}

HookResult HookTable::add_impl(const std::wstring& module, const void* base, void* target, void* detour, void** original,
                               const char* what, const char* note) {
    std::lock_guard<std::mutex> g(lock_);
    if (!initialize_locked()) return {false, backend_.last_status()};
    // A module the game loaded again at the same base has fresh bytes but its old hook is still known to the hook library
    // (it would answer "already created"): the old record goes first.
    for (auto it = records_.begin(); it != records_.end(); ++it) {
        if (it->target != target) continue;
        // Its image is gone and another module (or the same one at another base) sits at the address. MinHook cannot drop an enabled entry without writing the
        // original bytes back to the target, which would overwrite the other code there: the refusal stays.
        if (it->base != base || _wcsicmp(it->module.c_str(), module.c_str()) != 0) {
            if (what) {
                std::string old_name;
                for (wchar_t c : it->module) old_name += c < 0x80 ? static_cast<char>(c) : '?';
                LOG("netdll: hook %s at %p: address still held by a hook of the unloaded %s; not made", what, target, old_name.c_str());
            }
            return {false, "MH_ERROR_ALREADY_CREATED"};
        }
        backend_.remove(target);
        records_.erase(it);
        break;
    }
    if (!backend_.create(target, detour, original)) {
        const char* status = backend_.last_status();
        if (what) LOG("netdll: hook %s at %p: create failed", what, target);
        return {false, status};
    }
    if (!backend_.enable(target)) {
        const char* status = backend_.last_status();
        backend_.remove(target);
        if (what) LOG("netdll: hook %s at %p: enable failed", what, target);
        return {false, status};
    }
    records_.push_back({module, base, target, true});
    if (what) LOG("%s", hook_ok_line(what, target, note).c_str());
    return {true, "MH_OK"};
}

bool HookTable::add(const std::wstring& module, const void* base, void* target, void* detour, void** original,
                    const char* what, const char* note) {
    return add_impl(module, base, target, detour, original, what ? what : "?", note).ok;
}

HookResult HookTable::add_quiet(const std::wstring& module, const void* base, void* target, void* detour, void** original) {
    return add_impl(module, base, target, detour, original, nullptr, nullptr);
}

void HookTable::remove(const std::wstring& module, const void* base, void* target) {
    const void* now = module.empty() ? nullptr : resolver_(module);  // before the lock: the lookup takes the loader lock
    std::lock_guard<std::mutex> g(lock_);
    for (auto it = records_.begin(); it != records_.end(); ++it) {
        if (it->target != target) continue;
        if (_wcsicmp(it->module.c_str(), module.c_str()) != 0) return;  // the record belongs to another module
        if (module.empty() || may_touch(classify_target(base, now))) {
            if (it->enabled) backend_.disable(target);
            backend_.remove(target);
            records_.erase(it);
        }  // else the image is gone: no write, and the record stays because MinHook's entry does
        return;
    }
}

size_t HookTable::disable_batch(const Bases& bases, size_t& stale) {
    std::vector<HookRecord*> recs;
    std::vector<void*> targets;
    for (auto& r : records_) {
        if (!r.enabled) continue;
        if (!may_touch(state_of(r, bases))) { ++stale; continue; }
        recs.push_back(&r);
        targets.push_back(r.target);
    }
    if (recs.empty()) return 0;
    std::vector<void*> refused;
    const bool applied = backend_.disable_many(targets, refused);
    size_t off = 0;
    if (applied) {
        for (auto* r : recs) {
            if (std::find(refused.begin(), refused.end(), r->target) != refused.end()) continue;
            r->enabled = false;
            ++off;
        }
    } else {
        LOG("netdll: disabling %zu hooks in one go failed (%s); one by one", recs.size(), backend_.last_status());
        for (auto* r : recs)
            if (backend_.disable(r->target)) { r->enabled = false; ++off; }
    }
    return off;
}

size_t HookTable::disable_all() {
    size_t stale = 0, off = 0;
    const auto t0 = std::chrono::steady_clock::now();
    with_bases([&](const Bases& bases) { off = disable_batch(bases, stale); });
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    LOG("%s", hooks_off_line(off, static_cast<unsigned long long>(ms), stale).c_str());
    return stale;
}

size_t HookTable::shutdown() {
    size_t kept = 0;
    with_bases([&](const Bases& bases) {
        size_t stale_enabled = 0;
        disable_batch(bases, stale_enabled);  // the removal below then has nothing to suspend threads for
        // A record of an image that is gone or moved stays: MinHook still has its entry, and a module that comes back at the old
        // base must find its record (add replaces it) instead of an ALREADY_CREATED answer.
        std::erase_if(records_, [&](const HookRecord& r) {
            if (!may_touch(state_of(r, bases))) { ++kept; return false; }
            backend_.remove(r.target);
            return true;
        });
        if (initialized_) {
            if (kept == 0) {
                backend_.uninitialize();
                initialized_ = false;
            } else {
                LOG("netdll: %zu hook record(s) of unloaded images kept; the hook library is left initialised", kept);
            }
        }
    });
    return kept;
}

void ModuleHandlers::add(const std::wstring& name, Handler fn) {
    entries_.push_back({file_part_lower(name), [fn = std::move(fn)](HMODULE m, LoadOrigin) { fn(m); }});
}

void ModuleHandlers::add_with_origin(const std::wstring& name, OriginHandler fn) { entries_.push_back({file_part_lower(name), std::move(fn)}); }

size_t ModuleHandlers::on_loaded(const std::wstring& name, HMODULE base) const {
    const std::wstring f = file_part_lower(name);
    size_t n = 0;
    for (const auto& e : entries_) {
        if (e.name != f) continue;
        e.fn(base, LoadOrigin::Notification);
        ++n;
    }
    return n;
}

size_t ModuleHandlers::scan(const BaseResolver& resolver) const {
    size_t n = 0;
    for (const auto& e : entries_) {
        const void* b = resolver(e.name);
        if (!b) continue;
        e.fn(static_cast<HMODULE>(const_cast<void*>(b)), LoadOrigin::Scan);
        ++n;
    }
    return n;
}

}  // namespace LazyWorks::SF2Patch::netdll
