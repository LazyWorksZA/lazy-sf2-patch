// The brief screens' flat shapes through DSP (see brief_deco.h): one static line node for the full-screen backdrop and one for
// everything else, both moved to the back of the draw list so the menu's own text and the map draw over them.
//
// Menu thread only. DSP's node list is global and outlives the screen: brief_deco_close destroys both nodes (the screen's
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
void* g_back = nullptr;  // the backdrop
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
    g_back = dsp::create_line(g_dsp);
    if (!g_line || !g_back) {
        LOG("brief deco: a line node could not be created; the screen keeps the stock background");
        brief_deco_close();
        return;
    }
    // Made first and sent back first, so the backdrop ends up under the boxes.
    dsp::line_to_back(g_line);
    dsp::line_to_back(g_back);
    std::vector<deco::Segment> back;
    deco::fill_rows(back, 0, 0, 1024, 768, lobby_geometry().deco.kBack);
    add(g_back, back);
    dsp::line_visible(g_back, true);
    dsp::line_visible(g_line, true);
    g_boxes.clear();
    g_have = false;
    LOG("brief deco: open (%d backdrop segments)", static_cast<int>(back.size()));
}

void brief_deco_set(const std::vector<deco::Box>& boxes) {
    if (!g_line || (g_have && boxes == g_boxes)) return;
    g_boxes = boxes;
    g_have = true;
    dsp::line_clear(g_line);
    add(g_line, deco::segments(boxes));
}

void brief_deco_close() {
    if (g_dsp) {
        if (g_line) dsp::destroy_line(g_dsp, &g_line);
        if (g_back) dsp::destroy_line(g_dsp, &g_back);
        M::release_service(L"DSP", g_dsp);
    }
    g_dsp = g_line = g_back = nullptr;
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
    dsp::line_to_back(g_rule);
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
