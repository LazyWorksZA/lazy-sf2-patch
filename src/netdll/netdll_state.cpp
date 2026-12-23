// The netcode DLL's singletons: the counter, the hook table and the unloader. In their own file so that the test DLL which runs the
// multiplayer side without the exports can use the same ones (hooks/mp_hooks.h reads g_counter from every detour).
#include "netdll_internal.h"

namespace LazyWorks::SF2Patch::netdll {
namespace {
void anchor() {}  // an address inside this image
HookTable g_hooks(minhook_backend(), [](const std::wstring& m) { return loaded_base_of(m); });
Unloader g_unloader(g_hooks, g_counter, reinterpret_cast<const void*>(&anchor));
}  // namespace

HookCounter g_counter;
HookCounter& counter() { return g_counter; }
HookTable& hook_table() { return g_hooks; }
Unloader& unloader() { return g_unloader; }
}  // namespace LazyWorks::SF2Patch::netdll
