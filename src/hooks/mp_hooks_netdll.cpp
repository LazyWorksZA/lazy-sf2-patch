// The netcode DLL's side of mp_hooks.h: the DLL's HookTable (netdll_modules.h), which remembers each hook's module and base so the
// unload writes only to images that are still there. The log lines are winmm's own ("hook <what> at <target>: MH_OK") so that logs
// of the two DLLs stay comparable.
#include "hooks/mp_hooks.h"
#include "log.h"
#include "netdll/netdll_internal.h"

namespace LazyWorks::SF2Patch::hooks {

bool mp_hook_create(const wchar_t* module, const void* base, void* target, void* detour, void** original, const char* what) {
    const netdll::HookResult r = netdll::hook_table().add_quiet(module ? module : L"", base, target, detour, original);
    LOG("hook %s at %p: %s", what, target, r.status);
    return r.ok;
}

HookResult mp_hook_create_quiet(const wchar_t* module, const void* base, void* target, void* detour, void** original) {
    const netdll::HookResult r = netdll::hook_table().add_quiet(module ? module : L"", base, target, detour, original);
    return {r.ok, r.status};
}

void mp_hook_remove(const wchar_t* module, const void* base, void* target) {
    netdll::hook_table().remove(module ? module : L"", base, target);
}

}  // namespace LazyWorks::SF2Patch::hooks
