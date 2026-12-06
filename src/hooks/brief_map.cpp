// The lobby brief's map, drawn through the game's own retained-mode 2D service (DSP): the theatre's map picture as
// surfaces, every shown flight's route as one multi-colour line node, waypoint markers and labels as text nodes. The
// maths (transform, clipping, fit, zoom, pan) is brief_map.h; the DSP calls are dsp_api.h. View only here.
//
// Menu thread only. DSP's node list is global and outlives the screen, so every node made in brief_map_open is
// destroyed in brief_map_close (the screen's Exit, and the session's end). See lazy-sf2-recon: recon-notes §40.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "hooks/brief_map.h"
#include "hooks/dsp_api.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/lobby_brief.h"
#include "hooks/lobby_geometry.h"
#include "hooks/lobby_menu.h"
#include "hooks/lobby_splice.h"
#include "hooks/map_tips.h"
#include "hooks/mission_content.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace M = lobby_menu;
namespace B = briefmap;

constexpr DWORD kTerStamp = 0x51d21fa0, kTerSize = 0x46000, kTerVtableRva = 0x3543c;  // Core\TerrainEngine.dll
constexpr int kTerCurrent = 0x2c / 4;                                                 // Current record: writes a record pointer
constexpr DWORD kInpStamp = 0x51d21fcc, kInpSize = 0x30000, kInpVtableRva = 0x1f66c;  // Core\DirectInput.dll
constexpr int kInpCursor = 0x48 / 4, kInpAxis = 0x58 / 4;

constexpr int kPool = 64;          // text nodes: waypoint markers and labels
constexpr int kMaxLevels = 4;      // the stock map's MaxLevel; a level beyond the theatre's pictures shows the last picture, larger
constexpr int kBaseSide = 512;     // level 0's image side; each level doubles it (the stock Level1..4.MapWidth)
constexpr int kMarkerDx = -5, kMarkerDy = -9;  // the marker glyph's top-left from its waypoint's pixel
constexpr int kLabelDx = 8, kLabelDy = -9;
constexpr wchar_t kMarker[] = {0x25CB, 0};  // U+25CB, written as a code: the source has no BOM
constexpr uint32_t kLabelColour = 0x00ffffff, kAmber = 0x00e8b04a, kDimMark = 0x008b95a1;
// The stock Planning Map's icons (32x32 TGAs with alpha in Menu\MenuData.cat), loaded by name; their sizes on this map.
// See lazy-sf2-recon: recon-notes §41.
constexpr int kIconKinds = 3, kIconPool = 16;
constexpr const wchar_t* kIconFile[kIconKinds] = {L"WaypointIcon.tga", L"WaypointIPIcon.tga", L"WaypointTargetIcon.tga"};
constexpr wchar_t kHighlightFile[] = L"HighlightIcon.tga";
constexpr int kIconSize[kIconKinds] = {16, 16, 22};
constexpr int kFrameSize = 34;  // the selection frame (HighlightIcon.tga) around a flight's square
// The stock map's own state pictures of the same icons: "over" is green (the selected waypoint), "down" orange (the dragged one).
constexpr const wchar_t* kIconStateFile[2][kIconKinds] = {{L"WaypointOverIcon.tga", L"WaypointIPOverIcon.tga", L"WaypointTargetOverIcon.tga"},
                                                         {L"WaypointDownIcon.tga", L"WaypointIPDownIcon.tga", L"WaypointTargetDownIcon.tga"}};
// The stock Planning Map's unit icons (24-bit BMPs, no alpha: they draw as squares, as on the stock map) and the target area TGA.
constexpr int kUnitKinds = 5, kUnitPoolAir = 64, kUnitPoolNaval = 16;
constexpr int kUnitAirSize = 32, kTargetAreaSize = 64, kPickUnit = kUnitAirSize / 2;
constexpr wchar_t kUnitFile[kUnitKinds][32] = {L"TargetAreaIcon.tga", L"FriendlyNavalUnitIcon.bmp", L"EnemyNavalUnitIcon.bmp",
                                               L"FriendlyAircraftIcon.bmp", L"EnemyAircraftIcon.bmp"};
constexpr int kUnitPool[kUnitKinds] = {1, kUnitPoolNaval, kUnitPoolNaval, kUnitPoolAir, kUnitPoolAir};
constexpr int kUnitSize[kUnitKinds] = {kTargetAreaSize, kUnitAirSize, kUnitAirSize, kUnitAirSize, kUnitAirSize};
// Per-flight layers: the first kSlots listed flights each get a line node and a square, interleaved so a later flight draws over an earlier one.
constexpr int kSlots = 16, kHoverKinds = 4, kSpreadPx = 32, kPickHover = 16;
constexpr int kHoverFileKind[kHoverKinds] = {3, 4, 1, 2};   // unit kind of each hover square: friendly air, enemy air, friendly naval, enemy naval
constexpr int kHoverOf[kUnitKinds] = {-1, 2, 3, 0, 1};      // the inverse
constexpr int kDragSlop = 3, kPickWp = 10, kPickDrag = 9, kPickRoute = 6;

/// <summary>The current theatre's [Map] record as TerrainEngine holds it (strings copied).</summary>
struct RawTheatre {
    wchar_t name[260];
    wchar_t dir[260];
    wchar_t format[260];
    float width, height;
    int levels;
};

void copy_wide(wchar_t* dst, const wchar_t* src) {
    if (!src) {
        dst[0] = L'\0';
        return;
    }
    for (int i = 0; i < 259; ++i) {
        dst[i] = src[i];
        if (!src[i]) return;
    }
    dst[259] = L'\0';
}

// No C++ objects here (SEH): the record is game memory.
bool read_record(void* rec, RawTheatre* out) {
    __try {
        const BYTE* r = static_cast<const BYTE*>(rec);
        copy_wide(out->name, *reinterpret_cast<const wchar_t* const*>(r + 0x00));
        copy_wide(out->dir, *reinterpret_cast<const wchar_t* const*>(r + 0x08));
        copy_wide(out->format, *reinterpret_cast<const wchar_t* const*>(r + 0x38));
        out->width = *reinterpret_cast<const float*>(r + 0x3c);
        out->height = *reinterpret_cast<const float*>(r + 0x40);
        out->levels = *reinterpret_cast<const short*>(r + 0x44);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct TextNode {
    void* node = nullptr;
    bool visible = false;
    std::wstring text;
    int x = 0, y = 0;
    uint32_t colour = 0xff000000u;  // never equal to a set colour
};

struct Key {
    int level = -1;
    float cx = 0, cy = 0;
    int selected = -2, selected_wp = -2, hover = -2;
    uint32_t data = 0;
    bool overview = false, dragging = false;
    int drag_x = 0, drag_y = 0;
    bool operator==(const Key& o) const {
        return level == o.level && cx == o.cx && cy == o.cy && selected == o.selected && selected_wp == o.selected_wp && hover == o.hover && data == o.data &&
               overview == o.overview && dragging == o.dragging && drag_x == o.drag_x && drag_y == o.drag_y;
    }
};

struct IconNode {
    void* node = nullptr;
    bool visible = false;
    int x = 0, y = 0;
};

/// <summary>What the left button is down on: a waypoint this pilot may drag, any waypoint, a route, or nothing (the map pans).</summary>
struct Press {
    enum class Kind { None, Drag, Waypoint, Route } kind = Kind::None;
    bool on = false;
    bool unit = false;  // on a unit square: the pick keeps the view, even when it switches the brief's tab
    int flight = -1;
    size_t wp = 0;
    B::Px at{};
};
struct Drag {
    bool active = false;
    int flight = -1;
    size_t wp = 0;
    B::Px to{};
};

std::atomic<bool> g_open{false};
std::atomic<bool> g_close_req{false};
DWORD g_menu_thread = 0;
bool g_ok = false;  // the nodes exist
dsp::Rect g_rect{};
void* g_dsp = nullptr;
void* g_inp = nullptr;
void* g_surface[kMaxLevels] = {};
void* g_line = nullptr;
void* g_slot_line[kSlots] = {};  // slot k's line node, created before slot k's square
void* g_sel_line = nullptr;        // the selected flight's route, in front of the listed slots
void* g_hov_line = nullptr;        // a hovered listed flight's route, in front of the selected one
TextNode g_text[kPool];
IconNode g_icon[kIconKinds][kIconPool];
IconNode g_icon_state[2][kIconKinds];  // [0] selected, [1] dragged: one of each kind
bool g_icons_ok = false;
IconNode g_unit[kUnitKinds][kUnitPoolAir];
bool g_units_ok = false;
std::vector<units::Icon> g_units;
IconNode g_slot_sq[kSlots], g_sel_sq, g_sel_frame, g_hov_sq[kHoverKinds], g_hov_frame;
std::vector<B::Px> g_unit_px;  // parallel to g_units: the spread screen position; an icon not drawn sits far off, so it is never hit
int g_hover_icon = -1;
tips::Strings g_tip_text;  // read from the game once per open (the first tip asked)
bool g_tip_text_ready = false;
bool g_metric = false;
int g_clock_origin = -1;
int g_viewer = -1;
bool g_layers_told = false, g_slots_told = false;
bool g_units_full_told = false;
std::vector<int> g_editable;
int g_selected_wp = -1;
bool g_overview = false;
Press g_press;
Drag g_drag;
std::vector<BriefMapEvent> g_events;
int g_note_item = 0;
std::wstring g_theatre_name;
B::Theatre g_theatre;
B::View g_view;
Key g_key;
uint32_t g_data = 0;
uint32_t g_serial = 0;
route::Plan g_plan;
std::vector<route::Issue> g_issues;
std::vector<int> g_flights;
std::vector<int> g_pickable;  // the flights whose square a click selects, in any tab
int g_keep_view_for = -1;     // a square's flight was picked: no refit when the shown flights change for it
int g_selected = -1;
bool g_pool_full_told = false;
bool g_panning = false, g_moved = false;
B::Px g_last{};
int g_wheel = 0, g_notches = 0;

bool ter_build_ok() {
    static int state = 0;
    HMODULE m = GetModuleHandleW(L"TerrainEngine.dll");
    if (!m) return false;
    if (state == 0) state = is_expected_build(m, kTerStamp, kTerSize, "TerrainEngine.dll") ? 1 : -1;
    return state == 1;
}

bool inp_build_ok() {
    static int state = 0;
    HMODULE m = GetModuleHandleW(L"DirectInput.dll");
    if (!m) return false;
    if (state == 0) state = is_expected_build(m, kInpStamp, kInpSize, "DirectInput.dll") ? 1 : -1;
    return state == 1;
}

/// <summary>The current theatre's map record, through TER's Current slot.</summary>
bool read_theatre(RawTheatre* out) {
    void* ter = M::service(L"TER");
    if (!ter) return false;
    bool ok = false;
    HMODULE te = GetModuleHandleW(L"TerrainEngine.dll");
    if (te && *static_cast<void**>(ter) == at_rva(te, kTerVtableRva)) {
        void* rec = nullptr;
        using Current_t = int(__fastcall*)(void*, void*, void**);
        reinterpret_cast<Current_t>(vtable_slot(ter, kTerCurrent))(ter, nullptr, &rec);
        ok = rec && read_record(rec, out);
    }
    M::release_service(L"TER", ter);
    return ok;
}

/// <summary>The level image's path the way the stock map forms it: the theatre's directory, a backslash, the format with the
/// level number. A format that is not one plain %d is refused (it goes to a printf).</summary>
bool format_ok(const wchar_t* f) {
    int n = 0;
    for (const wchar_t* p = f; *p; ++p) {
        if (*p != L'%') continue;
        if (p[1] != L'd') return false;
        ++n;
        ++p;
    }
    return n == 1;
}

std::wstring level_path(const RawTheatre& t, int number) {
    wchar_t name[260];
    _snwprintf_s(name, _TRUNCATE, t.format, number);
    if (wcschr(name, L'\\')) return name;
    std::wstring dir = t.dir[0] ? t.dir : L".";
    if (dir.back() != L'\\') dir += L'\\';
    return dir + name;
}

/// <summary>Loads level `index`'s picture, falling back to the next lower file as the stock map does.</summary>
void* load_level(const RawTheatre& t, int index) {
    for (int n = index + 1; n >= 0; --n) {
        wchar_t bare[260];
        _snwprintf_s(bare, _TRUNCATE, t.format, n);
        void* s = dsp::load_surface(g_dsp, level_path(t, n).c_str());
        if (!s) s = dsp::load_surface(g_dsp, bare);
        if (s) {
            if (n != index + 1) LOG("brief map: level %d has no picture; level %d's is stretched in its place", index + 1, n);
            return s;
        }
    }
    return nullptr;
}

/// <summary>Every line node, in the order they are created (so in draw order).</summary>
std::vector<void**> all_lines() {
    std::vector<void**> v{&g_line};
    for (void*& l : g_slot_line) v.push_back(&l);
    v.push_back(&g_sel_line);
    v.push_back(&g_hov_line);
    return v;
}

/// <summary>Destroys every unit surface (pools, slot squares, selected and hover squares, frames) and resets them.</summary>
int destroy_slot_nodes() {
    int n = 0;
    auto kill = [&](IconNode& i) {
        if (i.node && g_dsp) {
            dsp::destroy_surface(g_dsp, &i.node);
            ++n;
        }
        i = IconNode{};
    };
    for (auto& kind : g_unit)
        for (IconNode& i : kind) kill(i);
    for (IconNode& i : g_slot_sq) kill(i);
    kill(g_sel_sq);
    kill(g_sel_frame);
    for (IconNode& i : g_hov_sq) kill(i);
    kill(g_hov_frame);
    return n;
}

int destroy_nodes() {
    int n = 0;
    if (g_dsp) {
        for (TextNode& t : g_text)
            if (t.node) {
                dsp::destroy_text(g_dsp, &t.node);
                ++n;
            }
        for (auto& kind : g_icon)
            for (IconNode& i : kind)
                if (i.node) {
                    dsp::destroy_surface(g_dsp, &i.node);
                    ++n;
                }
        for (auto& st : g_icon_state)
            for (IconNode& i : st)
                if (i.node) {
                    dsp::destroy_surface(g_dsp, &i.node);
                    ++n;
                }
        n += destroy_slot_nodes();
        for (void** l : all_lines())
            if (*l) {
                dsp::destroy_line(g_dsp, l);
                ++n;
            }
        for (void*& s : g_surface)
            if (s) {
                dsp::destroy_surface(g_dsp, &s);
                ++n;
            }
    }
    for (TextNode& t : g_text) t = TextNode{};
    for (auto& kind : g_icon)
        for (IconNode& i : kind) i = IconNode{};
    for (auto& st : g_icon_state)
        for (IconNode& i : st) i = IconNode{};
    g_icons_ok = false;
    g_units_ok = false;
    g_unit_px.clear();
    g_hover_icon = -1;
    for (void** l : all_lines()) *l = nullptr;
    for (void*& s : g_surface) s = nullptr;
    return n;
}

void release_services() {
    if (g_dsp) M::release_service(L"DSP", g_dsp);
    if (g_inp) M::release_service(L"INP", g_inp);
    g_dsp = g_inp = nullptr;
}

void do_close() {
    const int n = destroy_nodes();
    release_services();
    g_ok = false;
    g_panning = false;
    g_press = Press{};
    g_drag = Drag{};
    g_open = false;
    LOG("brief map: closed, %d nodes destroyed", n);
}

void fail(const char* why, const wchar_t* note) {
    const int n = destroy_nodes();
    release_services();
    g_ok = false;
    LOG("brief map: %s; the map is left out for this visit (%d nodes destroyed)", why, n);
    M::set_text(g_note_item, note);
}

bool cursor(B::Px* p) {
    if (!g_inp) return false;
    int xy[2] = {0, 0};
    using Cursor_t = void(__fastcall*)(void*, void*, int*);
    reinterpret_cast<Cursor_t>(vtable_slot(g_inp, kInpCursor))(g_inp, nullptr, xy);
    p->x = xy[0];
    p->y = xy[1];
    return true;
}

int wheel() {
    using Axis_t = int(__fastcall*)(void*, void*, int);
    return g_inp ? reinterpret_cast<Axis_t>(vtable_slot(g_inp, kInpAxis))(g_inp, nullptr, 2) : 0;
}

/// <summary>Whether the drag's flight and waypoint still exist in the plan (a remote change can shorten or drop them).</summary>
bool drag_valid() {
    return g_drag.flight >= 0 && static_cast<size_t>(g_drag.flight) < g_plan.flights.size() &&
           g_drag.wp < g_plan.flights[static_cast<size_t>(g_drag.flight)].wps.size();
}

bool in_list_of(const std::vector<int>& v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); }

bool in_rect(const B::Px& p) { return p.x >= g_rect.l && p.x < g_rect.r && p.y >= g_rect.t && p.y < g_rect.b; }

void set_text_node(TextNode& t, bool visible, const std::wstring& text, int x, int y, uint32_t colour) {
    if (!t.node) return;
    if (visible) {
        if (t.text != text) {
            dsp::text_set(t.node, text.c_str());
            t.text = text;
        }
        if (t.x != x || t.y != y) {
            dsp::text_position(t.node, x, y);
            t.x = x;
            t.y = y;
        }
        if (t.colour != colour) {
            dsp::text_colour_set(t.node, colour);
            t.colour = colour;
        }
    }
    if (t.visible != visible) {
        dsp::text_visible(t.node, visible);
        t.visible = visible;
    }
}

std::wstring label_of(const route::Flight& f, size_t wp) {
    return brief::detail::wide(brief::detail::cmd_name(f.wps[wp])) + L" +" + brief::detail::wide(brief::span_text(route::arrival(f, wp)));
}

void set_icon(IconNode& n, bool visible, int cx, int cy, int size) {
    if (!n.node) return;
    if (visible) {
        const int x = cx - size / 2, y = cy - size / 2;
        if (n.x != x || n.y != y || !n.visible) {
            dsp::surface_position(n.node, x, y);
            n.x = x;
            n.y = y;
        }
    }
    if (n.visible != visible) {
        dsp::surface_visible(n.node, visible);
        n.visible = visible;
    }
}

int unit_kind(units::Kind k) {
    return k == units::Kind::TargetArea ? 0 : k == units::Kind::FriendNaval ? 1 : k == units::Kind::EnemyNaval ? 2 : k == units::Kind::FriendAir ? 3 : 4;
}

/// <summary>A friendly aircraft icon whose flight is in a tab of the brief: the only icons a click or the frame acts on.</summary>
bool selectable_icon(int i) {
    return i >= 0 && static_cast<size_t>(i) < g_units.size() && g_units[static_cast<size_t>(i)].kind == units::Kind::FriendAir &&
           in_list_of(g_pickable, g_units[static_cast<size_t>(i)].flight);
}

/// <summary>The unit icons' screen positions (the waypoints' transform, then spread so no two squares overlap), into g_unit_px.</summary>
void compute_unit_px() {
    g_unit_px.clear();
    std::vector<bool> blocks;
    for (const units::Icon& ic : g_units) {
        g_unit_px.push_back(B::to_screen(g_theatre, g_view, static_cast<float>(ic.x), static_cast<float>(ic.y)));
        blocks.push_back(ic.kind != units::Kind::TargetArea);
    }
    B::spread_px(g_unit_px, blocks, kSpreadPx);
}

/// <summary>Puts each unit icon on its band's node, bottom to top (see B::layer_order), a fixed size at every zoom, hidden outside the map
/// rectangle. Returns the icon index drawn as the selected flight's square, or -1.</summary>
int place_units() {
    if (!g_units_ok) {
        g_unit_px.clear();
        return -1;
    }
    compute_unit_px();
    const std::vector<B::Layer> order = B::layer_order(g_units, g_flights, g_selected, g_hover_icon);
    int used[kUnitKinds] = {};
    bool slot_used[kSlots] = {}, sel_used = false, hov_used = false, full = false;
    int sel_icon = -1, listed = 0, background = 0;
    std::vector<bool> drawn(g_units.size(), false);
    for (const B::Layer& l : order) {
        const units::Icon& ic = g_units[l.icon];
        const B::Px p = g_unit_px[l.icon];
        if (!in_rect(p)) continue;
        const int kind = unit_kind(ic.kind);
        auto pool = [&](int pk) {
            if (used[pk] >= kUnitPool[pk]) {
                full = true;
                return false;
            }
            set_icon(g_unit[pk][used[pk]++], true, p.x, p.y, kUnitSize[pk]);
            return true;
        };
        bool ok = false;
        switch (l.band) {
        case B::Band::Target:
            ok = pool(kind);
            break;
        case B::Band::Background:
            ok = pool(kind);
            if (ok) ++background;
            break;
        case B::Band::Listed:
            if (l.slot >= 0 && l.slot < kSlots && !slot_used[l.slot]) {
                set_icon(g_slot_sq[l.slot], true, p.x, p.y, kUnitAirSize);
                slot_used[l.slot] = ok = true;
            } else {
                if (l.slot >= kSlots && !g_slots_told) {
                    g_slots_told = true;
                    LOG("map icons: more than %d listed flights; the rest share one layer", kSlots);
                }
                ok = pool(3);
            }
            if (ok) ++listed;
            break;
        case B::Band::Selected:
            if (!sel_used) {
                set_icon(g_sel_sq, true, p.x, p.y, kUnitAirSize);
                sel_used = ok = true;
                sel_icon = static_cast<int>(l.icon);
            } else {
                ok = pool(3);
            }
            if (ok) ++listed;
            break;
        case B::Band::Hovered:
            if (!hov_used && kHoverOf[kind] >= 0) {
                set_icon(g_hov_sq[kHoverOf[kind]], true, p.x, p.y, kUnitAirSize);
                hov_used = ok = true;
                for (int h = 0; h < kHoverKinds; ++h)
                    if (h != kHoverOf[kind]) set_icon(g_hov_sq[h], false, 0, 0, 0);
            } else {
                ok = pool(kind);
            }
            break;
        }
        drawn[l.icon] = ok;
    }
    for (int kind = 0; kind < kUnitKinds; ++kind)
        for (int i = used[kind]; i < kUnitPool[kind]; ++i) set_icon(g_unit[kind][i], false, 0, 0, 0);
    for (int k = 0; k < kSlots; ++k)
        if (!slot_used[k]) set_icon(g_slot_sq[k], false, 0, 0, 0);
    if (!sel_used) set_icon(g_sel_sq, false, 0, 0, 0);
    if (!hov_used)
        for (IconNode& n : g_hov_sq) set_icon(n, false, 0, 0, 0);
    for (size_t i = 0; i < drawn.size(); ++i)
        if (!drawn[i]) g_unit_px[i] = {-100000, -100000};
    if (full && !g_units_full_told) {
        g_units_full_told = true;
        LOG("map icons: %d icons, pool full", static_cast<int>(g_units.size()));
    }
    if (!g_layers_told && !g_units.empty()) {
        g_layers_told = true;
        LOG("map icons: layers: %d listed, %d background, frame on flight %d", listed, background, g_selected);
    }
    return sel_icon;
}

/// <summary>Puts every node where the view and the plan say.</summary>
void apply() {
    const B::detail::Pt tl = B::detail::top_left(g_theatre, g_view);
    const int side = static_cast<int>(B::detail::side(g_theatre, g_view));
    for (int i = 0; i < kMaxLevels; ++i) {
        if (!g_surface[i]) continue;
        const bool shown = i == g_view.level;
        if (shown) {
            dsp::surface_position(g_surface[i], static_cast<int>(std::lround(g_view.rect_x - tl.x)), static_cast<int>(std::lround(g_view.rect_y - tl.y)));
            dsp::surface_size(g_surface[i], side, side);
        }
        dsp::surface_visible(g_surface[i], shown);
    }

    // A waypoint being dragged is drawn where the cursor is; the flight's old route stays under it, dimmed.
    const bool dragging = g_drag.active && drag_valid();
    float dx = 0, dz = 0;
    route::Plan drawn;
    const route::Plan* plan = &g_plan;
    if (dragging) {
        const auto w = B::to_world(g_theatre, g_view, g_drag.to);
        dx = w.first;
        dz = w.second;
        drawn = B::moved(g_plan, g_drag.flight, g_drag.wp, dx, dz);
        plan = &drawn;
    }

    const int sel_icon = place_units();
    const bool hover_sel = selectable_icon(g_hover_icon) && g_units[static_cast<size_t>(g_hover_icon)].flight != g_selected;
    const int hover_flight = hover_sel ? g_units[static_cast<size_t>(g_hover_icon)].flight : -1;
    if (hover_sel && in_rect(g_unit_px[static_cast<size_t>(g_hover_icon)])) {
        set_icon(g_hov_frame, true, g_unit_px[static_cast<size_t>(g_hover_icon)].x, g_unit_px[static_cast<size_t>(g_hover_icon)].y, kFrameSize);
        set_icon(g_sel_frame, false, 0, 0, 0);
    } else {
        set_icon(g_hov_frame, false, 0, 0, 0);
        if (sel_icon >= 0) set_icon(g_sel_frame, true, g_unit_px[static_cast<size_t>(sel_icon)].x, g_unit_px[static_cast<size_t>(sel_icon)].y, kFrameSize);
        else set_icon(g_sel_frame, false, 0, 0, 0);
    }

    // A flight's route goes on its band's line node: selected, hovered, its list slot, or the shared one past the slots.
    auto line_for = [&](int fi) -> void* {
        if (fi >= 0 && fi == g_selected) return g_sel_line;
        if (fi >= 0 && fi == hover_flight) return g_hov_line;
        for (size_t k = 0; k < g_flights.size(); ++k)
            if (g_flights[k] == fi) return k < static_cast<size_t>(kSlots) ? g_slot_line[k] : g_line;
        return g_line;
    };
    for (void** l : all_lines()) dsp::line_clear(*l);
    if (dragging) {
        const route::Flight& old = g_plan.flights[static_cast<size_t>(g_drag.flight)];
        for (size_t i = 1; i < old.wps.size(); ++i) {
            B::detail::Pt a = B::detail::to_screen_f(g_theatre, g_view, old.wps[i - 1].x, old.wps[i - 1].z);
            B::detail::Pt b = B::detail::to_screen_f(g_theatre, g_view, old.wps[i].x, old.wps[i].z);
            if (B::detail::clip(a, b, g_rect.l, g_rect.t, g_rect.r, g_rect.b))
                dsp::line_add(line_for(g_drag.flight), {static_cast<int>(std::lround(a.x)), static_cast<int>(std::lround(a.y)), static_cast<int>(std::lround(b.x)),
                                                        static_cast<int>(std::lround(b.y)), 1, dsp::line_colour(kDimMark)});
        }
    }
    for (const B::Segment& s : B::route_segments_v2(*plan, g_flights, g_theatre, g_view, g_selected, g_selected_wp, g_issues))
        dsp::line_add(line_for(s.flight), {s.x1, s.y1, s.x2, s.y2, s.width, dsp::line_colour(s.colour)});
    if (dragging) {  // the dragged point's two legs in amber
        const route::Flight& f = plan->flights[static_cast<size_t>(g_drag.flight)];
        for (size_t i = (std::max<size_t>)(1, g_drag.wp); i <= g_drag.wp + 1 && i < f.wps.size(); ++i) {
            B::detail::Pt a = B::detail::to_screen_f(g_theatre, g_view, f.wps[i - 1].x, f.wps[i - 1].z);
            B::detail::Pt b = B::detail::to_screen_f(g_theatre, g_view, f.wps[i].x, f.wps[i].z);
            if (B::detail::clip(a, b, g_rect.l, g_rect.t, g_rect.r, g_rect.b))
                dsp::line_add(line_for(g_drag.flight), {static_cast<int>(std::lround(a.x)), static_cast<int>(std::lround(a.y)), static_cast<int>(std::lround(b.x)),
                                                        static_cast<int>(std::lround(b.y)), 2, dsp::line_colour(kAmber)});
        }
    }
    for (void** l : all_lines()) dsp::line_visible(*l, true);

    // The selected flight first, so a full pool drops the others' markers, not its own.
    std::vector<size_t> order;
    for (size_t k = 0; k < g_flights.size(); ++k)
        if (g_flights[k] == g_selected) order.push_back(k);
    for (size_t k = 0; k < g_flights.size(); ++k)
        if (g_flights[k] != g_selected) order.push_back(k);
    int used = 0, icons[kIconKinds] = {0, 0, 0};
    bool full = false;
    // A label that would land on one already placed is left out (its marker stays): the legs near the target are
    // close together, and the labels piled up unreadably. Width is an estimate of the menu font's average advance.
    struct LabelBox {
        int x0, y0, x1, y1;
    };
    std::vector<LabelBox> placed;
    bool state_used[2][kIconKinds] = {};
    auto put_marker = [&](const std::wstring& glyph_text, uint32_t colour, const std::wstring& text, uint32_t text_colour, B::Px p, int kind) {
        if (kind == -2) {
        } else if (kind >= 0 && g_icons_ok && icons[kind] < kIconPool) {
            set_icon(g_icon[kind][icons[kind]++], true, p.x, p.y, kIconSize[kind]);
        } else {
            if (used + 1 > kPool) { full = true; return; }
            set_text_node(g_text[used++], true, glyph_text, p.x + kMarkerDx, p.y + kMarkerDy, colour);
        }
        if (text.empty()) return;
        LabelBox box{p.x + kLabelDx, p.y + kLabelDy, p.x + kLabelDx + static_cast<int>(text.size()) * 8, p.y + kLabelDy + 16};
        for (const LabelBox& o : placed)
            if (box.x0 < o.x1 && o.x0 < box.x1 && box.y0 < o.y1 && o.y0 < box.y1) return;
        if (used + 1 > kPool) { full = true; return; }
        set_text_node(g_text[used++], true, text, p.x + kLabelDx, p.y + kLabelDy, text_colour);
        placed.push_back(box);
    };
    bool target_named = false;
    for (const size_t k : order) {
        const int fi = g_flights[k];
        if (fi < 0 || static_cast<size_t>(fi) >= plan->flights.size()) continue;
        const route::Flight& f = plan->flights[static_cast<size_t>(fi)];
        const uint32_t colour = B::flight_colour(k);
        for (size_t i = 0; i < f.wps.size(); ++i) {
            const route::Waypoint& w = f.wps[i];
            const B::Px p = B::to_screen(g_theatre, g_view, w.x, w.z);
            if (!in_rect(p)) continue;
            const bool is_drag = dragging && fi == g_drag.flight && i == g_drag.wp;
            const B::Icon icon = B::icon_for(w, false);
            const int kind = icon == B::Icon::Target ? 2 : icon == B::Icon::Ip ? 1 : 0;
            if (g_overview) {
                if (w.cmd == route::Cmd::Marshal) put_marker(kMarker, colour, L"hold " + brief::detail::wide(brief::span_text(w.loiter)), colour, p, -1);
                else if (w.objective) {
                    put_marker(kMarker, colour, target_named || f.target_area.empty() ? std::wstring() : brief::detail::wide(f.target_area), kLabelColour, p, 2);
                    target_named = true;
                }
                continue;
            }
            if (fi != g_selected) continue;  // the other flights are dashed lines only: no icons, no labels
            std::wstring text = label_of(f, i);
            uint32_t text_colour = kLabelColour;
            if (is_drag) {
                const float delta = route::detail::delta_of(g_plan.flights[static_cast<size_t>(fi)], f);
                text = brief::detail::wide(brief::detail::cmd_name(w)) + L" \u00B7 " + (delta < 0 ? L"-" : L"+") + brief::detail::wide(brief::span_text(delta));
                text_colour = kAmber;
            }
            const int st = is_drag ? 1 : static_cast<int>(i) == g_selected_wp ? 0 : -1;
            if (st >= 0 && g_icons_ok && !state_used[st][kind]) {
                set_icon(g_icon_state[st][kind], true, p.x, p.y, kIconSize[kind]);
                state_used[st][kind] = true;
                put_marker(kMarker, colour, text, text_colour, p, -2);
            } else {
                put_marker(kMarker, colour, text, text_colour, p, kind);
            }
        }
    }
    if (dragging) {  // where the point was
        const route::Waypoint& was = g_plan.flights[static_cast<size_t>(g_drag.flight)].wps[g_drag.wp];
        const B::Px p = B::to_screen(g_theatre, g_view, was.x, was.z);
        if (in_rect(p) && used + 2 <= kPool) {
            set_text_node(g_text[used++], true, kMarker, p.x + kMarkerDx, p.y + kMarkerDy, kDimMark);
            set_text_node(g_text[used++], true, L"was here", p.x + kLabelDx, p.y + kLabelDy, kDimMark);
        }
    }
    for (int kind = 0; kind < kIconKinds; ++kind)
        for (int i = icons[kind]; i < kIconPool; ++i) set_icon(g_icon[kind][i], false, 0, 0, 0);
    for (int st = 0; st < 2; ++st)
        for (int kind = 0; kind < kIconKinds; ++kind)
            if (!state_used[st][kind]) set_icon(g_icon_state[st][kind], false, 0, 0, 0);
    if (full && !g_pool_full_told) {
        g_pool_full_told = true;
        LOG("brief map: more than %d waypoint nodes in view; the rest are not drawn", kPool);
    }
    for (int i = used; i < kPool; ++i) set_text_node(g_text[i], false, std::wstring(), 0, 0, 0);
}

void zoom_at(int delta, B::Px about) {
    const int before = g_view.level;
    g_view = B::zoom(g_theatre, g_view, delta, about);
    if (g_view.level != before) LOG("brief map: zoom to level %d of %d", g_view.level + 1, static_cast<int>(g_theatre.level_px.size()));
}

}  // namespace

void brief_map_open(int rect_x, int rect_y, int rect_w, int rect_h, int note_item) {
    g_note_item = note_item;
    if (g_open) do_close();
    g_open = true;
    g_close_req = false;
    g_menu_thread = GetCurrentThreadId();
    g_ok = false;
    g_panning = g_moved = false;
    g_pool_full_told = false;
    g_units_full_told = false;
    g_units.clear();
    g_unit_px.clear();
    g_hover_icon = -1;
    g_tip_text_ready = false;
    g_layers_told = g_slots_told = false;
    g_notches = 0;
    g_key = Key{};
    g_serial = 0;
    g_data = 0;
    g_plan = route::Plan{};
    g_issues.clear();
    g_flights.clear();
    g_selected = -1;
    g_keep_view_for = -1;
    g_selected_wp = -1;
    g_overview = false;
    g_editable.clear();
    g_press = Press{};
    g_drag = Drag{};
    g_events.clear();
    g_rect = {rect_x, rect_y, rect_x + rect_w, rect_y + rect_h};

    if (!dsp::available() || !ter_build_ok()) {
        static bool told = false;
        if (!told) LOG("brief map: not available (the display manager or terrain engine is not the analysed build)");
        told = true;
        M::set_text(g_note_item, L"Map not available with this renderer");
        return;
    }
    g_dsp = M::service(L"DSP");
    if (!dsp::is_service(g_dsp)) {
        fail("the display service is not as expected", L"Map not available with this renderer");
        return;
    }
    RawTheatre t{};
    if (!read_theatre(&t) || !t.format[0] || !format_ok(t.format) || !(t.width > 0) || !(t.height > 0) || t.levels < 1) {
        fail("the current theatre has no usable [Map] record", L"This theatre has no map picture.");
        return;
    }
    g_theatre = B::Theatre{};
    g_theatre.width_m = t.width;
    g_theatre.height_m = t.height;
    for (int i = 0; i < kMaxLevels; ++i) g_theatre.level_px.push_back(kBaseSide << i);

    int pictures = 0;  // distinct picture files loaded
    int surfaces = 0;  // one per level
    for (int i = 0; i < static_cast<int>(g_theatre.level_px.size()); ++i) {
        const int pic = (std::min)(i, t.levels - 1);
        g_surface[i] = load_level(t, pic);
        if (!g_surface[i]) continue;
        ++surfaces;
        if (pic == i) ++pictures;
        dsp::surface_clip(g_surface[i], g_rect);
        dsp::surface_visible(g_surface[i], false);
    }
    if (pictures == 0) {
        fail("no map picture could be loaded", L"The map picture could not be loaded.");
        return;
    }
    // Draw order is creation order: the map, the target area, the background unit pools, the shared line node, then each listed slot
    // (a line node, then its square), the selected band (line, square, frame), the hovered band (line, one square per kind, frame), the
    // waypoint icons and the text. A failed unit load leaves the unit icons out and the map working.
    g_units_ok = true;
    auto load_unit = [&](IconNode& n, const wchar_t* file, int size) {
        if (!g_units_ok) return;
        n.node = dsp::load_surface(g_dsp, file);
        if (!n.node) {
            g_units_ok = false;
            LOG("map icons: %ls could not be loaded; the unit icons are off", file);
            return;
        }
        dsp::surface_size(n.node, size, size);
        dsp::surface_clip(n.node, g_rect);
        dsp::surface_visible(n.node, false);
    };
    auto make_line = [&](void** out) {
        *out = dsp::create_line(g_dsp);
        if (!*out) return false;
        dsp::line_clip(*out, g_rect);
        dsp::line_visible(*out, false);
        return true;
    };
    for (const int kind : {0, 1, 2, 4, 3})
        for (int i = 0; i < kUnitPool[kind]; ++i) load_unit(g_unit[kind][i], kUnitFile[kind], kUnitSize[kind]);
    if (!make_line(&g_line)) {
        fail("the line node could not be created", L"The map could not be drawn.");
        return;
    }
    for (int k = 0; k < kSlots; ++k) {
        if (!make_line(&g_slot_line[k])) {
            fail("a flight line node could not be created", L"The map could not be drawn.");
            return;
        }
        load_unit(g_slot_sq[k], kUnitFile[3], kUnitAirSize);
    }
    if (!make_line(&g_sel_line)) {
        fail("the selected-flight line node could not be created", L"The map could not be drawn.");
        return;
    }
    load_unit(g_sel_sq, kUnitFile[3], kUnitAirSize);
    load_unit(g_sel_frame, kHighlightFile, kFrameSize);
    if (!make_line(&g_hov_line)) {
        fail("the hovered-flight line node could not be created", L"The map could not be drawn.");
        return;
    }
    for (int h = 0; h < kHoverKinds; ++h) load_unit(g_hov_sq[h], kUnitFile[kHoverFileKind[h]], kUnitAirSize);
    load_unit(g_hov_frame, kHighlightFile, kFrameSize);
    if (!g_units_ok) destroy_slot_nodes();

    g_icons_ok = true;
    for (int kind = 0; kind < kIconKinds && g_icons_ok; ++kind)
        for (IconNode& n : g_icon[kind]) {
            n.node = dsp::load_surface(g_dsp, kIconFile[kind]);
            if (!n.node) {
                g_icons_ok = false;
                break;
            }
            dsp::surface_size(n.node, kIconSize[kind], kIconSize[kind]);
            dsp::surface_clip(n.node, g_rect);
            dsp::surface_visible(n.node, false);
        }
    for (int st = 0; st < 2 && g_icons_ok; ++st)
        for (int kind = 0; kind < kIconKinds && g_icons_ok; ++kind) {
            IconNode& n = g_icon_state[st][kind];
            n.node = dsp::load_surface(g_dsp, kIconStateFile[st][kind]);
            if (!n.node) {
                g_icons_ok = false;
                break;
            }
            dsp::surface_size(n.node, kIconSize[kind], kIconSize[kind]);
            dsp::surface_clip(n.node, g_rect);
            dsp::surface_visible(n.node, false);
        }
    if (!g_icons_ok) {
        for (auto& kind : g_icon)
            for (IconNode& n : kind) {
                if (n.node) dsp::destroy_surface(g_dsp, &n.node);
                n = IconNode{};
            }
        for (auto& st : g_icon_state)
            for (IconNode& n : st) {
                if (n.node) dsp::destroy_surface(g_dsp, &n.node);
                n = IconNode{};
            }
        LOG("brief map: the stock waypoint icons could not be loaded; glyph markers are used");
    }

    dsp::TextStyle style{};
    void* ini = M::menu_ini(1);
    bool parsed = ini && dsp::parse_text_style(g_dsp, &style, ini, L"MediumTextLeft");
    if (!parsed) {
        ini = M::menu_ini(0);
        parsed = ini && dsp::parse_text_style(g_dsp, &style, ini, L"MediumTextLeft");
    }
    if (!parsed) {
        fail("the text style could not be read", L"The map could not be drawn.");
        return;
    }
    for (TextNode& n : g_text) {
        n.node = dsp::create_text(g_dsp, &style);
        if (!n.node) {
            fail("a text node could not be created", L"The map could not be drawn.");
            return;
        }
        dsp::text_visible(n.node, false);
        dsp::text_clip(n.node, g_rect);
    }

    if (inp_build_ok()) {
        g_inp = M::service(L"INP");
        HMODULE di = GetModuleHandleW(L"DirectInput.dll");
        if (g_inp && (!di || *static_cast<void**>(g_inp) != at_rva(di, kInpVtableRva))) {
            M::release_service(L"INP", g_inp);
            g_inp = nullptr;
        }
    }
    if (!g_inp) LOG("brief map: the input service is not available; the wheel and dragging are off, the buttons zoom");
    g_wheel = wheel();

    g_view = B::View{};
    g_view.rect_x = rect_x;
    g_view.rect_y = rect_y;
    g_view.rect_w = rect_w;
    g_view.rect_h = rect_h;
    g_view.cx_m = g_theatre.width_m / 2;
    g_view.cy_m = g_theatre.height_m / 2;
    {
        const B::detail::Pt tl = B::detail::top_left(g_theatre, g_view);
        g_view = B::detail::with_top_left(g_theatre, g_view, tl.x, tl.y);
    }
    g_theatre_name = t.name;
    g_ok = true;
    M::set_text(g_note_item, L" ");
    LOG("brief map: open, theatre %ls, %d levels, %.0f x %.0f m, %d pictures, %d nodes", t.name, static_cast<int>(g_theatre.level_px.size()),
        t.width, t.height, pictures, surfaces + 1 + kPool);
}

void brief_map_close() {
    if (!g_open) return;
    if (GetCurrentThreadId() != g_menu_thread) {  // the session ended on another thread: the menu thread does it at its next frame
        g_close_req = true;
        return;
    }
    do_close();
}

void brief_map_frame(const BriefMapState& s) {
    if (!g_open) return;
    if (g_close_req.exchange(false)) {
        do_close();
        return;
    }
    if (!g_ok || !s.plan || !s.flights) return;

    if (s.serial != g_serial) {
        g_serial = s.serial;
        if (!brief::same_plan(g_plan, *s.plan)) {
            g_plan = *s.plan;
            ++g_data;
            if (g_drag.active || g_press.on) {
                LOG("brief map: the plan changed under a drag; the drag is cancelled");
                g_drag = Drag{};
                g_press = Press{};
                g_panning = false;
            }
        }
    }
    {
        static const std::vector<route::Issue> kNone;
        const std::vector<route::Issue>& now = s.issues ? *s.issues : kNone;
        bool same = now.size() == g_issues.size();
        for (size_t i = 0; same && i < now.size(); ++i) same = now[i].flight == g_issues[i].flight && now[i].wp == g_issues[i].wp;
        if (!same) {
            g_issues = now;
            ++g_data;
        }
    }
    if (s.units) {
        const std::vector<units::Icon>& now = *s.units;
        bool same = now.size() == g_units.size();
        for (size_t i = 0; same && i < now.size(); ++i)
            same = now[i].kind == g_units[i].kind && now[i].x == g_units[i].x && now[i].y == g_units[i].y && now[i].flight == g_units[i].flight;
        if (!same) {
            g_units = now;
            ++g_data;
            LOG("map icons: %d icons", static_cast<int>(g_units.size()));
        }
    } else if (!g_units.empty()) {
        g_units.clear();
        ++g_data;
    }
    g_pickable = s.pickable ? *s.pickable : *s.flights;
    if (*s.flights != g_flights) {
        g_flights = *s.flights;
        ++g_data;
        if (!g_flights.empty() && std::find(g_flights.begin(), g_flights.end(), g_keep_view_for) != g_flights.end()) {
            LOG("brief map: tab changed by a click on flight %d's square; the view is kept", g_keep_view_for);
        } else if (!g_flights.empty()) {
            g_view = B::fit(g_theatre, g_plan, g_flights, g_rect.l, g_rect.t, g_rect.r - g_rect.l, g_rect.b - g_rect.t);
            LOG("brief map: fit to %d flights at level %d of %d", static_cast<int>(g_flights.size()), g_view.level + 1,
                static_cast<int>(g_theatre.level_px.size()));
        }
    }
    g_selected = s.selected;
    if (g_selected == g_keep_view_for) g_keep_view_for = -1;
    g_selected_wp = s.selected_wp;
    g_overview = s.overview;
    g_metric = s.metric;
    g_viewer = s.viewer;
    g_clock_origin = s.clock_origin;
    if (s.editable) g_editable = *s.editable;
    else g_editable.clear();
    if (g_drag.active) {
        B::Px now;
        if (cursor(&now)) g_drag.to = {std::clamp(now.x, g_rect.l, g_rect.r - 1), std::clamp(now.y, g_rect.t, g_rect.b - 1)};
        if (!drag_valid()) g_drag = Drag{};
    }

    if (g_press.on && g_press.kind == Press::Kind::Drag && !g_drag.active) {
        B::Px now;
        if (cursor(&now) && std::abs(now.x - g_press.at.x) + std::abs(now.y - g_press.at.y) > kDragSlop) {
            g_drag = {true, g_press.flight, g_press.wp, now};
            LOG("brief map: drag of flight %d waypoint %d started", g_press.flight, static_cast<int>(g_press.wp));
        }
    }
    if (g_panning) {
        B::Px now;
        if (cursor(&now) && (now.x != g_last.x || now.y != g_last.y)) {
            g_view = B::pan(g_theatre, g_view, g_last.x - now.x, g_last.y - now.y);
            g_last = now;
            g_moved = true;
        }
    }

    {
        int h = -1;
        B::Px p;
        if (g_inp && !g_press.on && !g_drag.active && !g_panning && g_unit_px.size() == g_units.size() && cursor(&p) && in_rect(p))
            h = B::hit_icon(B::layer_order(g_units, g_flights, g_selected, g_hover_icon), g_unit_px, p, kPickHover);
        g_hover_icon = h;
    }

    Key k;
    k.level = g_view.level;
    k.cx = g_view.cx_m;
    k.cy = g_view.cy_m;
    k.selected = g_selected;
    k.selected_wp = g_selected_wp;
    k.hover = g_hover_icon;
    k.overview = g_overview;
    k.dragging = g_drag.active;
    k.drag_x = g_drag.to.x;
    k.drag_y = g_drag.to.y;
    k.data = g_data;
    if (k == g_key) return;
    g_key = k;
    apply();
}

std::wstring brief_map_tip() {
    if (!g_open || !g_ok || !g_inp || g_press.on || g_drag.active || g_panning) return L"";
    B::Px p;
    if (!cursor(&p) || !in_rect(p)) return L"";
    if (!g_tip_text_ready) {
        g_tip_text_ready = true;
        int found = 0, total = 0;
        static constexpr const wchar_t* kTipFiles[] = {L"PlanningMapScreen.str", L"MissionType.str", L"WaypointType.str"};
        bool loaded[3] = {};
        for (int i = 0; i < 3; ++i) loaded[i] = game_text_file(kTipFiles[i], true);
        g_tip_text = tips::from_game([&](const wchar_t* file, const wchar_t* key) -> const wchar_t* {
            ++total;
            const wchar_t* t = game_text(file, key);
            if (t && *t) ++found;
            return t;
        });
        for (int i = 0; i < 3; ++i)
            if (loaded[i]) game_text_file(kTipFiles[i], false);  // the texts are copied: released at once, as the stock map does on exit
        LOG("map tips: %d of %d texts from the game, the rest in English", found, total);
    }
    const auto plan_flight = [](int f) -> const route::Flight* {
        return f >= 0 && static_cast<size_t>(f) < g_plan.flights.size() ? &g_plan.flights[static_cast<size_t>(f)] : nullptr;
    };
    if (!g_overview && g_selected >= 0 && std::find(g_flights.begin(), g_flights.end(), g_selected) != g_flights.end()) {
        const std::vector<int> only_selected{g_selected};
        if (const auto wp = B::pick_waypoint(g_plan, only_selected, g_theatre, g_view, p, kPickWp)) {
            if (const route::Flight* f = plan_flight(wp->flight))
                return tips::one_line(tips::waypoint_tip(g_tip_text, *f, wp->wp, g_metric, brief::clock_text(route::arrival(*f, wp->wp), g_clock_origin)));
        }
    }
    if (g_hover_icon < 0 || static_cast<size_t>(g_hover_icon) >= g_units.size()) return L"";
    const units::Icon& ic = g_units[static_cast<size_t>(g_hover_icon)];
    switch (ic.kind) {
    case units::Kind::FriendAir:
    case units::Kind::EnemyAir:
        if (const route::Flight* f = plan_flight(ic.flight))
            return tips::one_line(tips::flight_tip(g_tip_text, *f, ic.kind == units::Kind::FriendAir, aircraft_full_name(f->type)));
        return L"";
    case units::Kind::FriendNaval:
    case units::Kind::EnemyNaval: return tips::one_line(tips::naval_tip(g_tip_text, ic.kind == units::Kind::FriendNaval));
    case units::Kind::TargetArea:
        // The icon has no flight of its own: it is the viewer's target.
        if (const route::Flight* f = plan_flight(g_viewer); f && !f->target_area.empty())
            return tips::one_line(tips::target_tip(g_tip_text, picker::wide(f->target_area)));
        return L"";
    }
    return L"";
}

void brief_map_event(const int* ev) {
    if (!g_open || !g_ok || !ev || !g_inp) return;
    if (ev[0] == 3 && ev[2] == 0) {  // the left button: pressed or released (see the menu click idiom)
        B::Px p;
        if ((ev[3] & 0xf) != 0) {
            if (g_press.on || !cursor(&p) || !in_rect(p)) return;
            g_press = Press{};
            g_press.on = true;
            g_press.at = p;
            if (!g_overview) {
                const std::vector<int> only_selected = g_selected >= 0 ? std::vector<int>{g_selected} : std::vector<int>{};
                if (const auto drag = B::hit_test(g_plan, g_editable, g_theatre, g_view, p, kPickDrag); drag && drag->flight == g_selected && in_list_of(g_flights, drag->flight)) {
                    g_press.kind = Press::Kind::Drag;
                    g_press.flight = drag->flight;
                    g_press.wp = drag->wp;
                } else if (const auto wp = B::pick_waypoint(g_plan, only_selected, g_theatre, g_view, p, kPickWp)) {
                    g_press.kind = Press::Kind::Waypoint;
                    g_press.flight = wp->flight;
                    g_press.wp = wp->wp;
                }
            }
            if (g_press.kind == Press::Kind::None) {
                const int fi = B::pick_route(g_plan, g_flights, g_theatre, g_view, p, kPickRoute);
                if (fi >= 0) {
                    g_press.kind = Press::Kind::Route;
                    g_press.flight = fi;
                }
            }
            if (g_press.kind == Press::Kind::None) {
                const int hit = g_unit_px.size() == g_units.size()
                                    ? B::hit_icon(B::layer_order(g_units, g_flights, g_selected, g_hover_icon), g_unit_px, p, kPickUnit)
                                    : -1;
                const int fi = selectable_icon(hit) ? g_units[static_cast<size_t>(hit)].flight : -1;
                if (fi >= 0) {
                    g_press.kind = Press::Kind::Route;
                    g_press.flight = fi;
                    g_press.unit = true;
                }
            }
            if (g_press.kind != Press::Kind::Drag) {
                g_panning = true;
                g_moved = false;
                g_last = p;
            }
        } else if (g_press.on) {
            const Press press = g_press;
            g_press = Press{};
            if (g_drag.active) {
                BriefMapEvent e;
                e.kind = BriefMapEvent::Kind::DragEnd;
                e.flight = g_drag.flight;
                e.wp = static_cast<int>(g_drag.wp);
                e.at = g_drag.to;
                g_events.push_back(e);
                LOG("brief map: drag of flight %d waypoint %d dropped at %d, %d", e.flight, e.wp, e.at.x, e.at.y);
                g_drag.active = false;
                g_key = Key{};
                return;
            }
            const bool click = press.kind == Press::Kind::Drag || !g_moved;
            if (g_panning) {
                g_panning = false;
                if (g_moved) LOG("brief map: panned, level %d of %d, centre %.0f, %.0f m", g_view.level + 1, static_cast<int>(g_theatre.level_px.size()), g_view.cx_m, g_view.cy_m);
            }
            if (click && press.kind != Press::Kind::None) {
                BriefMapEvent e;
                e.kind = press.kind == Press::Kind::Route ? BriefMapEvent::Kind::PickFlight : BriefMapEvent::Kind::PickWaypoint;
                if (press.unit) g_keep_view_for = press.flight;
                e.flight = press.flight;
                e.wp = static_cast<int>(press.wp);
                e.at = press.at;
                g_events.push_back(e);
            }
        }
    } else if (ev[0] == 2 && ev[2] == 2 && ev[3] == 1) {  // the wheel: the stock map zooms a level every second notch
        const int now = wheel();
        const int delta = now - g_wheel;
        g_wheel = now;
        B::Px p;
        if (delta == 0 || !cursor(&p)) return;
        if (!in_rect(p)) {
            const auto& box = lobby_geometry().brief.kLegRowsBox;
            if (p.x < box.x || p.x >= box.x + box.w || p.y < box.y || p.y >= box.y + box.h) return;
            const int dir = delta > 0 ? -1 : 1;
            if (!g_events.empty() && g_events.back().kind == BriefMapEvent::Kind::Scroll) {  // nothing drains while a popup is up: one pending event
                g_events.back().wp = std::clamp(g_events.back().wp + dir, -3, 3);
                return;
            }
            BriefMapEvent e;
            e.kind = BriefMapEvent::Kind::Scroll;
            e.wp = dir;
            e.at = p;
            g_events.push_back(e);
            return;
        }
        if (++g_notches < 2) return;
        g_notches = 0;
        zoom_at(delta < 0 ? -1 : 1, p);
    }
}

void brief_map_drop_scrolls() {
    g_events.erase(std::remove_if(g_events.begin(), g_events.end(), [](const BriefMapEvent& e) { return e.kind == BriefMapEvent::Kind::Scroll; }), g_events.end());
}

bool brief_map_poll(BriefMapEvent* out) {
    if (g_events.empty()) return false;
    *out = g_events.front();
    g_events.erase(g_events.begin());
    return true;
}

bool brief_map_drag(int* flight, int* wp, briefmap::Px* at) {
    if (!g_drag.active || !drag_valid()) return false;
    *flight = g_drag.flight;
    *wp = static_cast<int>(g_drag.wp);
    *at = g_drag.to;
    return true;
}

void brief_map_drag_cancel() {
    if (!g_drag.active && !g_press.on) return;
    g_drag = Drag{};
    g_press = Press{};
    g_panning = false;
    g_key = Key{};
    LOG("brief map: drag cancelled");
}

bool brief_map_cursor(int* x, int* y) {
    B::Px p;
    if (!cursor(&p)) return false;
    *x = p.x;
    *y = p.y;
    return true;
}

bool brief_map_world(briefmap::Px at, float* x, float* z) {
    if (!g_open || !g_ok) return false;
    const auto w = B::to_world(g_theatre, g_view, at);
    *x = w.first;
    *z = w.second;
    return true;
}

std::wstring brief_theatre_name() { return g_theatre_name; }

void brief_map_zoom_step(int delta) {
    if (!g_open || !g_ok) return;
    zoom_at(delta, {(g_rect.l + g_rect.r) / 2, (g_rect.t + g_rect.b) / 2});
}

}  // namespace LazyWorks::SF2Patch::hooks
