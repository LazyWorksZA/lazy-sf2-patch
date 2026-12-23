// The menu-code exports of the proxy. The popups of mod_screen that winmm.dll owns (Head Tracking) name this DLL as their MenuCodeDLL.
// The lobby screens and the lobby popups name the netcode DLL (netdll/netdll_menucode.cpp).
// See lazy-sf2-recon: recon-notes §42.1.
#include "hooks/hooks.h"
#include "hooks/menu_code_logic.h"
#include "hooks/mod_screen.h"

namespace {

LazyWorks::SF2Patch::hooks::MenuCodeStack g_open;  // menu thread; one entry per open screen of ours, top last (screens close top first)

}  // namespace

using namespace LazyWorks::SF2Patch::hooks;

/// <summary>Menu-code entry point: the menu system calls it on a screen's first frame.</summary>
extern "C" __declspec(dllexport) void __cdecl InitMenuCode(void* sys, void** handler) {
    const MenuOwner o = g_open.push(mod_screen::claims_init());
    if (handler) *handler = nullptr;
    if (o == MenuOwner::ModScreen) mod_screen::init_menu_code(sys, handler);
}

/// <summary>Menu-code exit: the menu system calls it when the screen closes (also one whose Init gave no handler).</summary>
extern "C" __declspec(dllexport) void __cdecl ExitMenuCode() {
    if (g_open.pop() == MenuOwner::ModScreen) mod_screen::exit_menu_code();
}
