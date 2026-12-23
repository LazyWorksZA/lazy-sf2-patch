// InitMenuCode and ExitMenuCode of the netcode DLL: the menu system calls them for every screen whose MenuCodeDLL names this DLL.
// Same dispatch as winmm's hooks/menu_code.cpp (hooks/menu_code_logic.h). mod_screen is compiled into this DLL with its own
// registry and installs no hook here: its popups come from the lobby archive.
#include <windows.h>

#include "hooks/mod_screen.h"
#include "netdll_internal.h"
#include "netdll_menucode.h"

namespace nd = LazyWorks::SF2Patch::netdll;
namespace ms = LazyWorks::SF2Patch::hooks::mod_screen;

namespace {
nd::LobbyMenuCode g_lobby;  // set by enable_multiplayer (netdll_core.cpp); empty when multiplayer is off

nd::MenuCodeTargets targets() {
    nd::MenuCodeTargets t;
    t.claims_popup = &ms::claims_init;
    t.popup_init = &ms::init_menu_code;
    t.popup_exit = &ms::exit_menu_code;
    t.lobby_init = g_lobby.init;
    t.lobby_exit = g_lobby.exit;
    return t;
}

nd::MenuCodeDispatch& dispatch() {
    static nd::MenuCodeDispatch d(nd::unloader(), nd::counter());
    return d;
}
}  // namespace

namespace LazyWorks::SF2Patch::netdll {
void set_lobby_menu_code(const LobbyMenuCode& lobby) { g_lobby = lobby; }
void install_menu_popups() {
    if (g_lobby.install_popups) g_lobby.install_popups();
}
}  // namespace LazyWorks::SF2Patch::netdll

/// <summary>Menu-code entry point: the menu system calls it on a screen's first frame.</summary>
extern "C" __declspec(dllexport) void __cdecl InitMenuCode(void* sys, void** handler) {
    dispatch().init(targets(), sys, handler);
}

/// <summary>Menu-code exit: the menu system calls it when the screen closes (also one whose Init gave no handler).</summary>
extern "C" __declspec(dllexport) void __cdecl ExitMenuCode() {
    dispatch().exit(targets());
}
