// The menu-code exports of the proxy. Every screen of the mod (the lobby screens, their popups and the popups of
// mod_screen) names this DLL as its MenuCodeDLL, so the menu system calls these two for all of them.
// See lazy-sf2-recon: recon-notes §42.1.
#include <vector>

#include "hooks/hooks.h"
#include "hooks/mod_screen.h"

namespace {

enum class Owner { Lobby, ModScreen };
std::vector<Owner> g_open;  // menu thread; one entry per open screen of ours, top last (screens close top first)

}  // namespace

using namespace LazyWorks::SF2Patch::hooks;

/// <summary>Menu-code entry point: the menu system calls it on a screen's first frame.</summary>
extern "C" __declspec(dllexport) void __cdecl InitMenuCode(void* sys, void** handler) {
    const Owner o = mod_screen::claims_init() ? Owner::ModScreen : Owner::Lobby;
    g_open.push_back(o);
    if (o == Owner::ModScreen) mod_screen::init_menu_code(sys, handler);
    else lobby_init_menu_code(sys, handler);
}

/// <summary>Menu-code exit: the menu system calls it when the screen closes (also one whose Init gave no handler).</summary>
extern "C" __declspec(dllexport) void __cdecl ExitMenuCode() {
    Owner o = Owner::Lobby;
    if (!g_open.empty()) {
        o = g_open.back();
        g_open.pop_back();
    }
    if (o == Owner::ModScreen) mod_screen::exit_menu_code();
    else lobby_exit_menu_code();
}
