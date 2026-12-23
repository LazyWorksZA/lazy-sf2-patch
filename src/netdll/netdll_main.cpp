// Netcode DLL, loaded through [System] NetworkLayerDLL when the player presses Multiplayer, unloaded when the main menu is set up.
// The exports and DllMain only; the work is in netdll_core.cpp, the menu-code exports in netdll_menucode.cpp.
// Until the switch (ticket 05, step 15c-2) the DLL runs no multiplayer: winmm.dll does.
// See lazy-sf2-recon: issues/netcode-dll/05-split.md (sections 4 and 12).
#include <windows.h>

#include "hooks/hook_util.h"
#include "log.h"
#include "netdll_core.h"
#include "netdll_internal.h"
#include "netdll_logic.h"

namespace nd = LazyWorks::SF2Patch::netdll;

namespace {
constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
/// <summary>Step 15c-2 turns this on, together with winmm.dll letting go of multiplayer.</summary>
constexpr bool kRunMultiplayer = false;

bool disabled_by_env() {
    wchar_t v[8] = {};
    return GetEnvironmentVariableW(L"LAZYSF2_DISABLE", v, 8) > 0 && v[0] == L'1';
}
}  // namespace

extern "C" __declspec(dllexport) void __cdecl InitDLL(HMODULE, void* system) {
    using namespace LazyWorks::SF2Patch;
    LOG("%s", nd::event_line(nd::Event::InitDLL));
    if (disabled_by_env()) {
        LOG("netdll: LAZYSF2_DISABLE=1: nothing is hooked, nothing is mounted");
        return;
    }
    if (!hooks::is_expected_build(GetModuleHandleW(nullptr), kExeTimestamp, kExeImageSize, "netdll")) return;
    nd::core_init(system, kRunMultiplayer);
}

extern "C" __declspec(dllexport) void __cdecl ExitDLL() { nd::core_exit(); }

/// <summary>Asked by winmm.dll's focus code (step 15c-2): is a multiplayer session live? Any thread, at any time while the DLL is mapped.</summary>
extern "C" __declspec(dllexport) int __cdecl LazySF2NetSessionLive() { return nd::core_session_live(); }

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    namespace log = LazyWorks::SF2Patch::log;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        log::open();  // the shared lazysf2.log: appends to winmm's, or makes it when winmm is not there
    } else if (reason == DLL_PROCESS_DETACH) {
        if (reserved) {
            nd::unloader().note_process_exit();  // the process is ending: no log line, no wait, no game call
        } else {
            LOG("%s", nd::event_line(nd::Event::Unload));
            log::close();
        }
    }
    return TRUE;
}
