// Developer test DLL for the netcode DLL's unload rules (netdll_unload.h). Built into build\<Config>\tools and loaded by
// lazysf2-net-tests only; never installed or shipped. It hooks a function the test program gives it, runs its own exit
// from inside that detour, and lets the program watch the image go away.
#include <windows.h>

#include "net/module_thread.h"
#include "netdll_menucode.h"
#include "netdll_modules.h"
#include "netdll_unload.h"

namespace nd = LazyWorks::SF2Patch::netdll;

namespace {

using TargetFn = int(__cdecl*)(int);
TargetFn o_target = nullptr;
nd::HookCounter g_counter;
nd::HookTable g_hooks(nd::minhook_backend(), [](const std::wstring& m) { return nd::loaded_base_of(m); });
volatile LONG g_hits = 0;
volatile LONG g_exit_inside = 0;

void __cdecl anchor() {}
nd::Unloader g_unloader(g_hooks, g_counter, reinterpret_cast<const void*>(&anchor));

bool g_claim_popup = false;
char g_trace[64] = {};
void trace(const char* s) { strcat_s(g_trace, s); }
nd::MenuCodeTargets g_menu_targets = {
    [] { return g_claim_popup; },
    [](void*, void**) { trace("P+ "); },
    [] { trace("P- "); },
    [](void*, void**) { trace("L+ "); },
    [] { trace("L- "); },
};
nd::MenuCodeDispatch g_menu(g_unloader, g_counter);

int __cdecl h_target(int x) {
    nd::HookGuard guard(g_counter);
    if (guard.closing()) return o_target(x);
    InterlockedIncrement(&g_hits);
    const int r = o_target(x);
    if (InterlockedExchange(&g_exit_inside, 0)) g_unloader.exit_dll(false);  // the exit runs with this detour on the stack
    return r;
}

int __cdecl h_multi(int) { return 1000; }

// A table whose module lookup the test program controls: the image of a stale record is "gone" or "back at the same base".
const void* g_stale_base = nullptr;
nd::HookTable g_stale_hooks(nd::minhook_backend(), [](const std::wstring&) { return g_stale_base; });

}  // namespace

extern "C" {

__declspec(dllexport) int __cdecl life_init(void* target) {
    if (!g_unloader.init_dll()) return 0;
    return g_hooks.add(L"", nullptr, target, reinterpret_cast<void*>(&h_target), reinterpret_cast<void**>(&o_target), "life target") ? 1 : 0;
}

/// <summary>The InitDLL and ExitDLL export paths of the real DLL (netdll_unload.h): the second visit must be accepted.</summary>
__declspec(dllexport) int __cdecl life_init_export(void* target) {
    return nd::run_init_export(g_unloader, g_counter, [&] {
               g_hooks.add(L"", nullptr, target, reinterpret_cast<void*>(&h_target), reinterpret_cast<void**>(&o_target), "life target");
           })
               ? 1
               : 0;
}

__declspec(dllexport) void __cdecl life_exit_export() {
    nd::run_guarded_export(g_counter, [] { g_unloader.exit_dll(false); });
}

/// <summary>The menu-code exports of the real DLL (netdll_menucode.h) with fake targets: each call is recorded in a trace.</summary>
__declspec(dllexport) void __cdecl life_menu_init(int claim_popup) {
    g_claim_popup = claim_popup != 0;
    g_menu.init(g_menu_targets, nullptr, nullptr);
}

__declspec(dllexport) void __cdecl life_menu_exit() { g_menu.exit(g_menu_targets); }
__declspec(dllexport) const char* __cdecl life_menu_trace() { return g_trace; }
__declspec(dllexport) void __cdecl life_menu_no_targets() { g_menu_targets = {}; }

/// <summary>Several hooks in the table at once, for the batch disable: every target gets the same detour (returns 1000).</summary>
__declspec(dllexport) int __cdecl life_multi_on(void** targets, int n) {
    int made = 0;
    for (int i = 0; i < n; ++i) {
        void* orig = nullptr;
        if (g_hooks.add(L"", nullptr, targets[i], reinterpret_cast<void*>(&h_multi), &orig, "multi target")) ++made;
    }
    return made;
}
__declspec(dllexport) int __cdecl life_multi_off() { return static_cast<int>(g_hooks.disable_all()); }
__declspec(dllexport) int __cdecl life_multi_shutdown() { return static_cast<int>(g_hooks.shutdown()); }

/// <summary>The stale-record exports: a table with a controlled module base (null = the image is gone).</summary>
__declspec(dllexport) void __cdecl life_stale_set_base(void* base) { g_stale_base = base; }
__declspec(dllexport) int __cdecl life_stale_add(void* target, void* base) {
    void* orig = nullptr;
    return g_stale_hooks.add(L"stale.dll", base, target, reinterpret_cast<void*>(&h_multi), &orig, "stale target") ? 1 : 0;
}
__declspec(dllexport) int __cdecl life_stale_shutdown() { return static_cast<int>(g_stale_hooks.shutdown()); }

__declspec(dllexport) void __cdecl life_arm_exit() { InterlockedExchange(&g_exit_inside, 1); }
__declspec(dllexport) long __cdecl life_hits() { return g_hits; }
__declspec(dllexport) int __cdecl life_release_pending() { return g_unloader.release_pending() ? 1 : 0; }

/// <summary>A worker of module_thread that outlives the exit: sleeps, then sets *done (memory of the test program).</summary>
__declspec(dllexport) int __cdecl life_start_worker(volatile LONG* done, int ms) {
    return LazyWorks::SF2Patch::module_thread::start([done, ms] {
               Sleep(static_cast<DWORD>(ms));
               InterlockedExchange(done, 1);
           })
               ? 1
               : 0;
}

}

BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) { return TRUE; }
