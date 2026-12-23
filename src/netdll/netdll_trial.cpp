// The trial hooks (netdll_trial.h): pass-through detours on one function of FlightEngine.dll and one of SingleMission.dll.
#include "netdll_trial.h"

#include <atomic>
#include <cstdio>
#include <string>

#include "hooks/hook_util.h"
#include "log.h"

namespace LazyWorks::SF2Patch::netdll::trial {
namespace {

constexpr size_t kCount = sizeof(kTargets) / sizeof(kTargets[0]);
using Target_t = void(__cdecl*)();
Target_t o_target[kCount] = {};
std::atomic<bool> g_log_first[kCount];  // the first call after each hook logs once
HookTable* g_hooks = nullptr;
HookCounter* g_counter = nullptr;

std::string module_ascii(size_t i) {
    std::string s;
    for (const wchar_t* w = kTargets[i].module; *w; ++w) s += static_cast<char>(*w);
    return s;
}

/// <summary>"FlightEngine.dll+0x2de0".</summary>
std::string target_name(size_t i) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "+0x%x", kTargets[i].rva);
    return module_ascii(i) + buf;
}

template <size_t I>
void __cdecl d_target() {
    HookGuard guard(*g_counter);
    if (!guard.closing() && g_log_first[I].exchange(false)) LOG("netdll: trial hook %s called (first call of this load)", target_name(I).c_str());
    o_target[I]();
}

void on_loaded(size_t i, HMODULE m, LoadOrigin origin) {
    const Target& t = kTargets[i];
    if (!hooks::is_expected_build(m, t.stamp, t.size, "netdll trial")) return;
    auto* target = static_cast<unsigned char*>(hooks::at_rva(m, t.rva));
    switch (check_prologue(target, m, t)) {
        case Prologue::AlreadyHooked: return;  // the notification and the scan can both see a module
        case Prologue::Unexpected:
            LOG("netdll: trial hook not made: the first bytes of %s are not the expected ones", target_name(i).c_str());
            return;
        case Prologue::Match: break;
    }
    void* detour = i == 0 ? reinterpret_cast<void*>(&d_target<0>) : reinterpret_cast<void*>(&d_target<1>);
    g_log_first[i] = true;
    if (!g_hooks->add(t.module, m, target, detour, reinterpret_cast<void**>(&o_target[i]),
                      ("trial " + target_name(i)).c_str(), origin_note(origin)))
        g_log_first[i] = false;
}

}  // namespace

void register_trial(ModuleHandlers& handlers, HookTable& hooks, HookCounter& counter) {
    g_hooks = &hooks;
    g_counter = &counter;
    for (size_t i = 0; i < kCount; ++i)
        handlers.add_with_origin(kTargets[i].module, [i](HMODULE m, LoadOrigin o) { on_loaded(i, m, o); });
}

}  // namespace LazyWorks::SF2Patch::netdll::trial
