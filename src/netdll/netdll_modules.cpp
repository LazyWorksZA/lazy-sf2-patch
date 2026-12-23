#include "netdll_modules.h"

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

TargetState HookTable::state_of(const HookRecord& r) const {
    if (r.module.empty()) return TargetState::SameBase;
    return classify_target(r.base, resolver_(r.module));
}

bool HookTable::initialize() {
    if (initialized_) return true;
    initialized_ = backend_.initialize();
    if (!initialized_) LOG("netdll: hook library did not initialise");
    return initialized_;
}

bool HookTable::add(const std::wstring& module, const void* base, void* target, void* detour, void** original,
                    const char* what, const char* note) {
    if (!initialized_ && !initialize()) return false;
    // A module the game loaded again at the same base has fresh bytes but its old hook is still known to the hook library
    // (it would answer "already created"): the old record goes first.
    for (auto it = records_.begin(); it != records_.end(); ++it) {
        if (it->target != target) continue;
        if (_wcsicmp(it->module.c_str(), module.c_str()) != 0) {  // its image is gone and another module sits at the address
            std::string old_name;
            for (wchar_t c : it->module) old_name += c < 0x80 ? static_cast<char>(c) : '?';
            LOG("netdll: hook %s at %p: address still held by a hook of the unloaded %s; not made", what, target, old_name.c_str());
            return false;
        }
        backend_.remove(target);
        records_.erase(it);
        break;
    }
    if (!backend_.create(target, detour, original)) {
        LOG("netdll: hook %s at %p: create failed", what, target);
        return false;
    }
    if (!backend_.enable(target)) {
        backend_.remove(target);
        LOG("netdll: hook %s at %p: enable failed", what, target);
        return false;
    }
    records_.push_back({module, base, target, true});
    LOG("%s", hook_ok_line(what, target, note).c_str());
    return true;
}

size_t HookTable::disable_all() {
    size_t stale = 0;
    for (auto& r : records_) {
        if (!r.enabled) continue;
        if (!may_touch(state_of(r))) { ++stale; continue; }
        if (backend_.disable(r.target)) r.enabled = false;
    }
    return stale;
}

size_t HookTable::shutdown() {
    size_t stale = 0;
    for (auto& r : records_) {
        if (!may_touch(state_of(r))) { ++stale; continue; }
        if (r.enabled) backend_.disable(r.target);
        backend_.remove(r.target);
    }
    records_.clear();
    if (initialized_) {
        if (stale == 0) {
            backend_.uninitialize();
            initialized_ = false;
        } else {
            LOG("netdll: %zu hook record(s) of unloaded images; the hook library is left initialised", stale);
        }
    }
    return stale;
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
