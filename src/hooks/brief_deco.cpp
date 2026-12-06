// The brief screens' flat shapes through DSP (see brief_deco.h): one static line node. It is left where it is made, after the screen's
// own nodes: the screen's BackgroundImage is a node of the same list, so a node sent to the back would sit under the picture (nothing
// showed, live 2026-12-06). The shapes therefore draw over the menu's text and must not cover any (outlines, rules, frames).
//
// Menu thread only. DSP's node list is global and outlives the screen: brief_deco_close destroys the node (the screen's
// Exit; the next screen opens its own). Nothing is drawn when DSP is not the analysed build.
#include <windows.h>

#include <vector>

#include "hooks/brief_deco.h"
#include "hooks/dsp_api.h"
#include "hooks/hooks.h"
#include "hooks/lobby_geometry.h"
#include "hooks/lobby_menu.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace M = lobby_menu;

void* g_dsp = nullptr;
void* g_line = nullptr;  // the boxes
std::vector<deco::Box> g_boxes;
bool g_have = false;

void add(void* node, const std::vector<deco::Segment>& segs) {
    for (const deco::Segment& s : segs) dsp::line_add(node, {s.x1, s.y1, s.x2, s.y2, s.width, dsp::line_colour(s.colour)});
}

}  // namespace

void brief_deco_open() {
    brief_deco_close();
    if (!dsp::available()) return;
    g_dsp = M::service(L"DSP");
    if (!dsp::is_service(g_dsp)) {
        if (g_dsp) M::release_service(L"DSP", g_dsp);
        g_dsp = nullptr;
        return;
    }
    g_line = dsp::create_line(g_dsp);
    if (!g_line) {
        LOG("brief deco: a line node could not be created; the screen keeps the stock background");
        brief_deco_close();
        return;
    }
    dsp::line_visible(g_line, true);
    g_boxes.clear();
    g_have = false;
    LOG("brief deco: open");
}

void brief_deco_set(const std::vector<deco::Box>& boxes) {
    if (!g_line || (g_have && boxes == g_boxes)) return;
    g_boxes = boxes;
    g_have = true;
    dsp::line_clear(g_line);
    add(g_line, deco::segments(boxes));
    dsp::line_visible(g_line, true);  // a clear hides the node; the map's lines are shown again after theirs too
}

void brief_deco_close() {
    if (g_dsp) {
        if (g_line) dsp::destroy_line(g_dsp, &g_line);
        M::release_service(L"DSP", g_dsp);
    }
    g_dsp = g_line = nullptr;
    g_boxes.clear();
    g_have = false;
}

bool brief_deco_active() { return g_line != nullptr; }

namespace {
void* g_rule_dsp = nullptr;
void* g_rule = nullptr;  // the tab rules' node
}  // namespace

void session_tab_rules_close() {
    if (g_rule_dsp) {
        if (g_rule) dsp::destroy_line(g_rule_dsp, &g_rule);
        M::release_service(L"DSP", g_rule_dsp);
    }
    g_rule_dsp = g_rule = nullptr;
}

void session_tab_rules_open() {
    session_tab_rules_close();
    if (!dsp::available()) return;
    g_rule_dsp = M::service(L"DSP");
    if (!dsp::is_service(g_rule_dsp)) {
        if (g_rule_dsp) M::release_service(L"DSP", g_rule_dsp);
        g_rule_dsp = nullptr;
        return;
    }
    g_rule = dsp::create_line(g_rule_dsp);
    if (!g_rule) {
        LOG("lobby: the tab rules' line node could not be created; the tabs keep no rule");
        session_tab_rules_close();
        return;
    }
    const LobbyGeometry::Session& s = lobby_geometry().session;
    std::vector<deco::Segment> segs;
    deco::fill_rows(segs, s.kTabFlightsX, s.kTabY + s.kTabRuleDy, s.kTabFlightsW, s.kTabRuleH, s.kTabRule);
    deco::fill_rows(segs, s.kTabPilotsX, s.kTabY + s.kTabRuleDy, s.kTabPilotsW, s.kTabRuleH, s.kTabRule);
    add(g_rule, segs);
    dsp::line_visible(g_rule, true);
    static bool told = false;
    if (!told) {
        told = true;
        LOG("lobby: gold rules under the Flights and Pilots tabs (%d segments)", static_cast<int>(segs.size()));
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
