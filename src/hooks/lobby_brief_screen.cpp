// The briefing screen's menu code (board 20, brief_item::v2). Stub for the one-screen layout: Back and Ready work, the rest of the
// screen stays as spliced until the renderers of the v2 plan land here. Menu thread only.
#include <windows.h>

#include "hooks/hooks.h"
#include "hooks/lobby_menu.h"
#include "hooks/lobby_splice.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace M = lobby_menu;
namespace I = brief_item::v2;

bool g_open = false;

/// <summary>Back to the lobby screen the session is on (the hidden go-to items hold the destinations).</summary>
void go_back() { M::post(M::kCmdGoTo, net_session_role() == NetRole::Host ? I::kToHost : I::kToJoin); }

}  // namespace

void brief_screen_open() {
    g_open = true;
    lobby_briefing_opened();  // the roster shows "In briefing"; the host and join screens' init closes it again
    LOG("lobby: brief screen opened");
}

void brief_screen_close() { g_open = false; }

void brief_screen_event(const int* /*ev*/) {}

void brief_screen_frame() {}

void brief_screen_click(int item) {
    if (!g_open) return;
    if (item == I::kBack) {
        go_back();
    } else if (item == I::kReady) {
        if (M::who().host) {
            go_back();
        } else {
            std::wstring msg;
            M::toggle_ready(&msg);
        }
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
