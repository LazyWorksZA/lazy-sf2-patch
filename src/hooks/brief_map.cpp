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
#include "hooks/lobby_menu.h"
#include "hooks/lobby_splice.h"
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
constexpr int kMaxLevels = 3;      // the stock map's MaxLevel (4) less one
constexpr int kBaseSide = 512;     // level 0's image side; each level doubles it (the stock Level1..3.MapWidth)
constexpr int kMarkerDx = -5, kMarkerDy = -9;  // the marker glyph's top-left from its waypoint's pixel
constexpr int kLabelDx = 8, kLabelDy = -9;
constexpr wchar_t kMarker[] = {0x25CB, 0};  // U+25CB, written as a code: the source has no BOM
constexpr uint32_t kLabelColour = 0x00ffffff;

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
    int selected = -2;
    uint32_t data = 0;
    bool operator==(const Key& o) const { return level == o.level && cx == o.cx && cy == o.cy && selected == o.selected && data == o.data; }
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
TextNode g_text[kPool];
B::Theatre g_theatre;
B::View g_view;
Key g_key;
uint32_t g_data = 0;
uint32_t g_serial = 0;
route::Plan g_plan;
std::vector<int> g_flights;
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

int destroy_nodes() {
    int n = 0;
    if (g_dsp) {
        for (TextNode& t : g_text)
            if (t.node) {
                dsp::destroy_text(g_dsp, &t.node);
                ++n;
            }
        if (g_line) {
            dsp::destroy_line(g_dsp, &g_line);
            ++n;
        }
        for (void*& s : g_surface)
            if (s) {
                dsp::destroy_surface(g_dsp, &s);
                ++n;
            }
    }
    for (TextNode& t : g_text) t = TextNode{};
    g_line = nullptr;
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
    g_open = false;
    LOG("brief map: closed, %d nodes destroyed", n);
}

void fail(const char* why, const wchar_t* note) {
    const int n = destroy_nodes();
    release_services();
    g_ok = false;
    LOG("brief map: %s; the map is left out for this visit (%d nodes destroyed)", why, n);
    M::set_text(brief_item::kMapNote, note);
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

    dsp::line_clear(g_line);
    for (const B::Segment& s : B::route_segments(g_plan, g_flights, g_theatre, g_view, g_selected))
        dsp::line_add(g_line, {s.x1, s.y1, s.x2, s.y2, s.width, dsp::line_colour(s.colour)});
    dsp::line_visible(g_line, true);

    // The selected flight first, so a full pool drops the others' markers, not its own.
    std::vector<size_t> order;
    for (size_t k = 0; k < g_flights.size(); ++k)
        if (g_flights[k] == g_selected) order.push_back(k);
    for (size_t k = 0; k < g_flights.size(); ++k)
        if (g_flights[k] != g_selected) order.push_back(k);
    int used = 0;
    bool full = false;
    // A label that would land on one already placed is left out (its marker stays): the legs near the target are
    // close together, and the labels piled up unreadably. Width is an estimate of the menu font's average advance.
    struct LabelBox {
        int x0, y0, x1, y1;
    };
    std::vector<LabelBox> placed;
    for (const size_t k : order) {
        const int fi = g_flights[k];
        if (fi < 0 || static_cast<size_t>(fi) >= g_plan.flights.size()) continue;
        const route::Flight& f = g_plan.flights[static_cast<size_t>(fi)];
        for (size_t i = 0; i < f.wps.size(); ++i) {
            const B::Px p = B::to_screen(g_theatre, g_view, f.wps[i].x, f.wps[i].z);
            if (!in_rect(p)) continue;
            const std::wstring text = fi == g_selected ? label_of(f, i) : std::wstring();
            bool label = !text.empty();
            LabelBox box{p.x + kLabelDx, p.y + kLabelDy, p.x + kLabelDx + static_cast<int>(text.size()) * 8, p.y + kLabelDy + 16};
            if (label) {
                for (const LabelBox& o : placed)
                    if (box.x0 < o.x1 && o.x0 < box.x1 && box.y0 < o.y1 && o.y0 < box.y1) {
                        label = false;
                        break;
                    }
            }
            if (used + (label ? 2 : 1) > kPool) {
                full = true;
                continue;
            }
            set_text_node(g_text[used++], true, kMarker, p.x + kMarkerDx, p.y + kMarkerDy, B::flight_colour(k));
            if (label) {
                set_text_node(g_text[used++], true, text, p.x + kLabelDx, p.y + kLabelDy, kLabelColour);
                placed.push_back(box);
            }
        }
    }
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

void brief_map_open(int rect_x, int rect_y, int rect_w, int rect_h) {
    if (g_open) do_close();
    g_open = true;
    g_close_req = false;
    g_menu_thread = GetCurrentThreadId();
    g_ok = false;
    g_panning = g_moved = false;
    g_pool_full_told = false;
    g_notches = 0;
    g_key = Key{};
    g_serial = 0;
    g_data = 0;
    g_plan = route::Plan{};
    g_flights.clear();
    g_selected = -1;
    g_rect = {rect_x, rect_y, rect_x + rect_w, rect_y + rect_h};

    if (!dsp::available() || !ter_build_ok()) {
        static bool told = false;
        if (!told) LOG("brief map: not available (the display manager or terrain engine is not the analysed build)");
        told = true;
        M::set_text(brief_item::kMapNote, L"Map not available with this renderer");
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
    for (int i = 0; i < (std::min)(t.levels, kMaxLevels); ++i) g_theatre.level_px.push_back(kBaseSide << i);

    int pictures = 0;
    for (int i = 0; i < static_cast<int>(g_theatre.level_px.size()); ++i) {
        g_surface[i] = load_level(t, i);
        if (!g_surface[i]) continue;
        ++pictures;
        dsp::surface_clip(g_surface[i], g_rect);
        dsp::surface_visible(g_surface[i], false);
    }
    if (pictures == 0) {
        fail("no map picture could be loaded", L"The map picture could not be loaded.");
        return;
    }
    g_line = dsp::create_line(g_dsp);
    if (!g_line) {
        fail("the line node could not be created", L"The map could not be drawn.");
        return;
    }
    dsp::line_clip(g_line, g_rect);
    dsp::line_visible(g_line, false);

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
    g_ok = true;
    M::set_text(brief_item::kMapNote, L" ");
    LOG("brief map: open, theatre %ls, %d levels, %.0f x %.0f m, %d pictures, %d nodes", t.name, static_cast<int>(g_theatre.level_px.size()),
        t.width, t.height, pictures, pictures + 1 + kPool);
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
        }
    }
    if (*s.flights != g_flights) {
        g_flights = *s.flights;
        ++g_data;
        if (!g_flights.empty()) {
            g_view = B::fit(g_theatre, g_plan, g_flights, g_rect.l, g_rect.t, g_rect.r - g_rect.l, g_rect.b - g_rect.t);
            LOG("brief map: fit to %d flights at level %d of %d", static_cast<int>(g_flights.size()), g_view.level + 1,
                static_cast<int>(g_theatre.level_px.size()));
        }
    }
    g_selected = s.selected;

    if (g_panning) {
        B::Px now;
        if (cursor(&now) && (now.x != g_last.x || now.y != g_last.y)) {
            g_view = B::pan(g_theatre, g_view, g_last.x - now.x, g_last.y - now.y);
            g_last = now;
            g_moved = true;
        }
    }

    Key k;
    k.level = g_view.level;
    k.cx = g_view.cx_m;
    k.cy = g_view.cy_m;
    k.selected = g_selected;
    k.data = g_data;
    if (k == g_key) return;
    g_key = k;
    apply();
}

void brief_map_event(const int* ev) {
    if (!g_open || !g_ok || !ev || !g_inp) return;
    if (ev[0] == 3 && ev[2] == 0) {  // the left button: pressed or released (see the menu click idiom)
        B::Px p;
        if ((ev[3] & 0xf) != 0) {
            if (!g_panning && cursor(&p) && in_rect(p)) {
                g_panning = true;
                g_moved = false;
                g_last = p;
            }
        } else if (g_panning) {
            g_panning = false;
            if (g_moved) LOG("brief map: panned, level %d of %d, centre %.0f, %.0f m", g_view.level + 1, static_cast<int>(g_theatre.level_px.size()), g_view.cx_m, g_view.cy_m);
        }
    } else if (ev[0] == 2 && ev[2] == 2 && ev[3] == 1) {  // the wheel: the stock map zooms a level every second notch
        const int now = wheel();
        const int delta = now - g_wheel;
        g_wheel = now;
        B::Px p;
        if (delta == 0 || !cursor(&p) || !in_rect(p)) return;
        if (++g_notches < 2) return;
        g_notches = 0;
        zoom_at(delta < 0 ? -1 : 1, p);
    }
}

void brief_map_zoom_step(int delta) {
    if (!g_open || !g_ok) return;
    zoom_at(delta, {(g_rect.l + g_rect.r) / 2, (g_rect.t + g_rect.b) / 2});
}

}  // namespace LazyWorks::SF2Patch::hooks
