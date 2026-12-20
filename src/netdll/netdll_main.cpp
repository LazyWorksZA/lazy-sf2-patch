// Netcode DLL (ticket 01 spike): loaded through [System] NetworkLayerDLL. Registers no service and hooks nothing;
// it only logs its lifecycle. See lazy-sf2-recon: issues/netcode-dll/spec.md.
#include <windows.h>

#include "hooks/hook_util.h"
#include "netdll_logic.h"

namespace {
constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
}

extern "C" __declspec(dllexport) void __cdecl InitDLL(HMODULE, void*) {
    using namespace LazyWorks::SF2Patch;
    LOG("%s", netdll::event_line(netdll::Event::InitDLL));
    hooks::is_expected_build(GetModuleHandleW(nullptr), kExeTimestamp, kExeImageSize, "netdll");
}

extern "C" __declspec(dllexport) void __cdecl ExitDLL() {
    using namespace LazyWorks::SF2Patch;
    LOG("%s", netdll::event_line(netdll::Event::ExitDLL));
}

BOOL APIENTRY DllMain(HMODULE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_DETACH) {
        LOG("%s", LazyWorks::SF2Patch::netdll::event_line(LazyWorks::SF2Patch::netdll::Event::Unload));
    }
    return TRUE;
}
