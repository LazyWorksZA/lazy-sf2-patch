#pragma once
// Pure part of the menu-code exports (InitMenuCode/ExitMenuCode): which owner an Init belongs to and which one the matching Exit goes to.
// Shared by winmm.dll (hooks/menu_code.cpp) and the netcode DLL (netdll/netdll_menucode.h). Menu thread only.
// See lazy-sf2-recon: recon-notes §42.1.
#include <cstddef>
#include <vector>

namespace LazyWorks::SF2Patch::hooks {

enum class MenuOwner { Lobby, ModScreen };

/// <summary>One entry per open screen of ours, top last: screens close top first, so an Exit belongs to the latest open Init.</summary>
class MenuCodeStack {
public:
    /// <summary>An InitMenuCode: `popup_claimed` is true when mod_screen asked for this screen. Returns the owner.</summary>
    MenuOwner push(bool popup_claimed) {
        const MenuOwner o = popup_claimed ? MenuOwner::ModScreen : MenuOwner::Lobby;
        open_.push_back(o);
        return o;
    }

    /// <summary>An ExitMenuCode (also one whose Init gave no handler). With no open screen (an Exit without an Init) it is the lobby's.</summary>
    MenuOwner pop() {
        if (open_.empty()) return MenuOwner::Lobby;
        const MenuOwner o = open_.back();
        open_.pop_back();
        return o;
    }

    size_t depth() const { return open_.size(); }

private:
    std::vector<MenuOwner> open_;
};

}  // namespace LazyWorks::SF2Patch::hooks
