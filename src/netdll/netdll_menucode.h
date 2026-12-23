#pragma once
// The menu-code exports of the netcode DLL (InitMenuCode, ExitMenuCode): the dispatch to the lobby or to a mod_screen popup,
// with the unloader told about every screen. The targets are plain function pointers so a test DLL can use the same dispatch
// with fakes; netdll_menucode.cpp fills them with mod_screen and, from step 15, the lobby.
// See lazy-sf2-recon: issues/netcode-dll/05-split.md (4.1 item 7, step 14), recon-notes §42.1.
#include "hooks/menu_code_logic.h"
#include "log.h"
#include "netdll_modules.h"
#include "netdll_unload.h"

namespace LazyWorks::SF2Patch::netdll {

/// <summary>Who gets the calls. Any member may be null (then the call is dropped, and InitMenuCode gives no handler).</summary>
struct MenuCodeTargets {
    bool (*claims_popup)() = nullptr;                    // mod_screen::claims_init
    void (*popup_init)(void*, void**) = nullptr;         // mod_screen::init_menu_code
    void (*popup_exit)() = nullptr;                      // mod_screen::exit_menu_code
    void (*lobby_init)(void*, void**) = nullptr;         // lobby_init_menu_code (step 15)
    void (*lobby_exit)() = nullptr;                      // lobby_exit_menu_code (step 15)
};

/// <summary>
/// Both exports hold a HookGuard for the whole call. Init tells the unloader a screen opened before any handler runs; Exit runs the
/// owner's exit first and tells the unloader last. If ExitDLL has run, that last Exit starts the deferred release, and the release
/// worker waits for this guard to be gone and for the game thread to pump a message before it lets the image go; the module also
/// holds the unloader's own reference, so the game's FreeLibrary right after this export returns cannot unmap it.
/// </summary>
class MenuCodeDispatch {
public:
    MenuCodeDispatch(Unloader& unloader, HookCounter& counter) : unloader_(unloader), counter_(counter) {}

    void init(const MenuCodeTargets& t, void* sys, void** handler) {
        HookGuard guard(counter_);
        if (handler) *handler = nullptr;
        const hooks::MenuOwner o = stack_.push(t.claims_popup && t.claims_popup());
        unloader_.menu_opened();
        if (o == hooks::MenuOwner::ModScreen && t.popup_init) t.popup_init(sys, handler);
        else if (o == hooks::MenuOwner::Lobby && t.lobby_init) t.lobby_init(sys, handler);
        else LOG("netdll: InitMenuCode: no handler (%s side is not in this DLL)", o == hooks::MenuOwner::Lobby ? "the lobby" : "the popup");
    }

    void exit(const MenuCodeTargets& t) {
        HookGuard guard(counter_);
        const hooks::MenuOwner o = stack_.pop();
        if (o == hooks::MenuOwner::ModScreen) {
            if (t.popup_exit) t.popup_exit();
        } else if (t.lobby_exit) {
            t.lobby_exit();
        }
        unloader_.menu_closed();
    }

private:
    Unloader& unloader_;
    HookCounter& counter_;
    hooks::MenuCodeStack stack_;  // menu thread
};

/// <summary>What step 15 fills in: the lobby's side, which is multiplayer code and not in this DLL until then.</summary>
struct LobbyMenuCode {
    void (*init)(void*, void**) = nullptr;  // lobby_init_menu_code
    void (*exit)() = nullptr;               // lobby_exit_menu_code
    void (*install_popups)() = nullptr;     // install_lobby_popups: registers the archive popups with mod_screen
};

/// <summary>Sets the lobby's side (before InitDLL's body runs install_menu_popups). Empty by default.</summary>
void set_lobby_menu_code(const LobbyMenuCode& lobby);
/// <summary>InitDLL: runs the lobby's popup registration, if the lobby's side is set.</summary>
void install_menu_popups();

}  // namespace LazyWorks::SF2Patch::netdll
