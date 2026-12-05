#pragma once
// Thin thiscall wrappers over the game's retained-mode 2D service (DSP, DisplayManagerDX10.dll): surfaces, line nodes and
// text nodes that the game draws in its own menu frame. Menu thread only. Every call is behind `available()`.
// See lazy-sf2-recon: recon-notes §40.1, §40.4, §40.5.
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks::dsp {

struct Rect {
    int l, t, r, b;
};

struct Segment {
    int x1, y1, x2, y2, width;
    uint32_t colour;  // as line_colour() made it
};
static_assert(sizeof(Segment) == 24, "the game copies 24 bytes per segment");

/// <summary>The game's text style record (0x230 bytes), filled by parse_text_style.</summary>
struct TextStyle {
    alignas(4) unsigned char raw[0x230];
};

/// <summary>DisplayManagerDX10.dll is the build analysed. Logs once when it is not.</summary>
bool available();
/// <summary>`svc` (from the system's GetService(L"DSP")) is the display manager object of that build.</summary>
bool is_service(void* svc);

/// <summary>The one place the colour byte order is decided. `rgb` is 0x00RRGGBB, as the menu ini reader packs a colour.</summary>
uint32_t line_colour(uint32_t rgb);
uint32_t text_colour(uint32_t rgb);

void* load_surface(void* dsp, const wchar_t* file);  // 0 when the file cannot be loaded
void destroy_surface(void* dsp, void** surface);
void* create_text(void* dsp, const TextStyle* style);
void destroy_text(void* dsp, void** text);
void* create_line(void* dsp);
void destroy_line(void* dsp, void** line);
/// <summary>False when the ini has no such section.</summary>
bool parse_text_style(void* dsp, TextStyle* out, void* ini, const wchar_t* section);

void surface_visible(void* s, bool on);
void surface_position(void* s, int x, int y);
void surface_size(void* s, int w, int h);
void surface_clip(void* s, const Rect& r);

void line_visible(void* l, bool on);
void line_clear(void* l);
void line_add(void* l, const Segment& seg);
void line_clip(void* l, const Rect& r);
/// <summary>Moves the node first in the draw list: under the menu's own items and every node made after it.</summary>
void line_to_back(void* l);

void text_visible(void* t, bool on);
void text_position(void* t, int x, int y);
void text_set(void* t, const wchar_t* text);
void text_colour_set(void* t, uint32_t rgb);
void text_clip(void* t, const Rect& r);

}  // namespace LazyWorks::SF2Patch::hooks::dsp
