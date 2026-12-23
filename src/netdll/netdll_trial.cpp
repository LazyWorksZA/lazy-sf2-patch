// The trial hook (netdll_trial.h): a pass-through detour on WreckObject.dll's initialiser, created from the module notification.
#include "netdll_trial.h"

#include <atomic>

#include "hooks/hook_util.h"
#include "log.h"

namespace LazyWorks::SF2Patch::netdll::trial {
namespace {

using InitObjectDLL_t = void(__cdecl*)(void*, void*);
InitObjectDLL_t o_init = nullptr;
HookTable* g_hooks = nullptr;
HookCounter* g_counter = nullptr;
std::atomic<bool> g_log_first{false};  // the first call after each load logs once

void __cdecl d_init(void* a, void* b) {
    HookGuard guard(*g_counter);
    if (!guard.closing() && g_log_first.exchange(false))
        LOG("netdll: trial hook WreckObject.dll+0x1430 called (first call of this load)");
    o_init(a, b);
}

void on_loaded(HMODULE m) {
    if (!hooks::is_expected_build(m, kStamp, kSize, "netdll trial")) return;
    auto* target = static_cast<unsigned char*>(hooks::at_rva(m, kRva));
    if (target[0] == 0xE9) return;  // already hooked in this image (the notification and the scan can both see a module)
    if (!prologue_matches(target)) {
        LOG("netdll: trial hook not made: the first bytes of WreckObject.dll+0x1430 are not the expected ones");
        return;
    }
    g_log_first = true;
    if (!g_hooks->add(kModule, m, target, reinterpret_cast<void*>(&d_init), reinterpret_cast<void**>(&o_init),
                      "trial WreckObject.dll+0x1430"))
        g_log_first = false;
}

}  // namespace

void register_trial(ModuleHandlers& handlers, HookTable& hooks, HookCounter& counter) {
    g_hooks = &hooks;
    g_counter = &counter;
    handlers.add(kModule, &on_loaded);
}

}  // namespace LazyWorks::SF2Patch::netdll::trial
