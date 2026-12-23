// Developer test DLL for the netcode DLL's unload rules (netdll_unload.h). Built into build\<Config>\tools and loaded by
// lazysf2-net-tests only; never installed or shipped. It hooks a function the test program gives it, runs its own exit
// from inside that detour, and lets the program watch the image go away.
#include <windows.h>

#include "net/module_thread.h"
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

int __cdecl h_target(int x) {
    nd::HookGuard guard(g_counter);
    if (guard.closing()) return o_target(x);
    InterlockedIncrement(&g_hits);
    const int r = o_target(x);
    if (InterlockedExchange(&g_exit_inside, 0)) g_unloader.exit_dll(false);  // the exit runs with this detour on the stack
    return r;
}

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
