// winmm's side of mp_hooks.h: MinHook directly, as the multiplayer files did before the seam.
#include "hooks/mp_hooks.h"

#include "hooks/hook_util.h"

namespace LazyWorks::SF2Patch::hooks {

bool mp_hook_create(const wchar_t*, const void*, void* target, void* detour, void** original, const char* what) {
    return create_and_enable(target, detour, original, what);
}

HookResult mp_hook_create_quiet(const wchar_t*, const void*, void* target, void* detour, void** original) {
    MH_STATUS s = MH_CreateHook(target, detour, original);
    if (s == MH_OK) s = MH_EnableHook(target);
    return {s == MH_OK, MH_StatusToString(s)};
}

void mp_hook_remove(const wchar_t*, const void*, void* target) {
    (void)MH_RemoveHook(target);
}

}  // namespace LazyWorks::SF2Patch::hooks
