// Developer test DLL for the netcode DLL's multiplayer side (ticket 05, step 15c-1): the real body (netdll_core.cpp), the multiplayer
// group compiled for the netcode DLL, and a few exports to start and end multiplayer without the game. The real DLL has only its five
// exports; these are only here. Built into build\<Config>\tools and loaded by lazysf2-net-tests; never installed or shipped.
#include <windows.h>

#include <enet/enet.h>

#include <atomic>
#include <string>

#include "hooks/hooks.h"
#include "hooks/mod_screen.h"
#include "hooks/mp_hooks.h"
#include "log.h"
#include "net/module_thread.h"
#include "netdll_core.h"
#include "netdll_internal.h"
#include "netdll_logic.h"

namespace nd = LazyWorks::SF2Patch::netdll;
namespace hk = LazyWorks::SF2Patch::hooks;

namespace {
using ProbeFn = int(__cdecl*)(int);
ProbeFn o_probe = nullptr;

#pragma optimize("", off)
__declspec(noinline) int __cdecl probe_target(int x) {
    int y = x * 3;
    return y + 7;
}
#pragma optimize("", on)

int __cdecl h_probe(int x) {
    hk::DetourGuard guard;
    if (guard.closing()) return o_probe(x);
    return o_probe(x) + 1000;
}
}  // namespace

extern "C" {

__declspec(dllexport) int __cdecl mp_init(int multiplayer) { return nd::core_init(nullptr, multiplayer != 0) ? 1 : 0; }
__declspec(dllexport) void __cdecl mp_exit() { nd::core_exit(); }
__declspec(dllexport) int __cdecl mp_live() { return nd::core_session_live(); }
/// <summary>The export of the real DLL (winmm's lookup calls it), with a switch for a test: a live session needs a peer, and a test has none.</summary>
std::atomic<int> g_force_live{0};
__declspec(dllexport) int __cdecl LazySF2NetSessionLive() { return g_force_live.load() ? 1 : nd::core_session_live(); }
__declspec(dllexport) void __cdecl mp_force_live(int v) { g_force_live.store(v); }
__declspec(dllexport) int __cdecl mp_role() { return static_cast<int>(hk::net_session_role()); }
__declspec(dllexport) int __cdecl mp_phase() { return static_cast<int>(nd::unloader().phase()); }
__declspec(dllexport) int __cdecl mp_popups() { return static_cast<int>(hk::mod_screen::popup_count()); }
__declspec(dllexport) int __cdecl mp_workers() { return LazyWorks::SF2Patch::module_thread::running(); }
/// <summary>A worker of the DLL (own module reference) that runs for ms milliseconds.</summary>
__declspec(dllexport) int __cdecl mp_slow_worker(int ms) {
    return LazyWorks::SF2Patch::module_thread::start([ms] { Sleep(static_cast<DWORD>(ms)); }) ? 1 : 0;
}
__declspec(dllexport) int __cdecl mp_closing() { return nd::g_counter.closing() ? 1 : 0; }
__declspec(dllexport) long __cdecl mp_in_flight() { return nd::g_counter.in_flight(); }
__declspec(dllexport) unsigned long long __cdecl mp_entries() { return nd::g_counter.entries(); }
__declspec(dllexport) int __cdecl mp_hooks() { return static_cast<int>(nd::hook_table().size()); }

/// <summary>A host session on the loopback address. 1 if it opened.</summary>
__declspec(dllexport) int __cdecl mp_host(int port) {
    std::string why;
    return hk::net_session_host(static_cast<uint16_t>(port), "TEST", "test-password", &why, "127.0.0.1") ? 1 : 0;
}
/// <summary>A client session toward a port on the loopback address (nobody needs to listen). 1 if it opened.</summary>
__declspec(dllexport) int __cdecl mp_join(int port) {
    std::string why;
    return hk::net_session_join("127.0.0.1", static_cast<uint16_t>(port), "TEST", "test-password", &why) ? 1 : 0;
}
__declspec(dllexport) void __cdecl mp_close() { hk::net_session_close(); }

/// <summary>ENet's clock through the shim: initialize, read, deinitialize. 1 if the clock moves forward.</summary>
__declspec(dllexport) int __cdecl mp_enet_clock() {
    if (enet_initialize() != 0) return 0;
    const enet_uint32 a = enet_time_get();
    Sleep(30);
    const enet_uint32 b = enet_time_get();
    enet_deinitialize();
    return b - a >= 20 && b - a < 2000 ? 1 : 0;
}

/// <summary>The hook seam on a function of this DLL: mp_hook_create, mp_hook_create_quiet and mp_hook_remove on the DLL's table.</summary>
__declspec(dllexport) int __cdecl mp_probe_make() {
    return hk::mp_hook_create(L"", nullptr, reinterpret_cast<void*>(&probe_target), reinterpret_cast<void*>(&h_probe),
                              reinterpret_cast<void**>(&o_probe), "test probe")
               ? 1
               : 0;
}
__declspec(dllexport) int __cdecl mp_probe_make_quiet() {
    const hk::HookResult r = hk::mp_hook_create_quiet(L"", nullptr, reinterpret_cast<void*>(&probe_target), reinterpret_cast<void*>(&h_probe),
                                                      reinterpret_cast<void**>(&o_probe));
    return r.ok && std::string(r.status) == "MH_OK" ? 1 : 0;
}
__declspec(dllexport) void __cdecl mp_probe_remove() { hk::mp_hook_remove(L"", nullptr, reinterpret_cast<void*>(&probe_target)); }
__declspec(dllexport) int __cdecl mp_probe_call(int x) {
    int(__cdecl* volatile f)(int) = &probe_target;
    return f(x);
}

}  // extern "C"

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    namespace log = LazyWorks::SF2Patch::log;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        log::open();
    } else if (reason == DLL_PROCESS_DETACH) {
        if (reserved) {
            nd::unloader().note_process_exit();
        } else {
            LOG("%s", nd::event_line(nd::Event::Unload));
            log::close();
        }
    }
    return TRUE;
}
