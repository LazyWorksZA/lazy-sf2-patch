// Wrappers over DSP's vtable slots (thiscall, called through the repo's __fastcall pattern: ecx = this, edx unused).
// Signatures confirmed in lazy-sf2-recon: recon-notes §40.1 and §40.5.
#include "hooks/dsp_api.h"

#include <windows.h>

#include "hooks/hook_util.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks::dsp {
namespace {

constexpr DWORD kDspStamp = 0x51d9db69, kDspSize = 0x2c000;  // Core\DisplayManagerDX10.dll
constexpr DWORD kDspVtableRva = 0x1f9d4;

constexpr int kLoadSurface = 0x34 / 4, kDestroySurface = 0x38 / 4, kCreateText = 0x3c / 4, kDestroyText = 0x40 / 4;
constexpr int kCreateLine = 0x4c / 4, kDestroyLine = 0x50 / 4, kParseTextStyle = 0x60 / 4;
constexpr int kSurfVisible = 0x08 / 4, kSurfPosition = 0x14 / 4, kSurfSize = 0x20 / 4, kSurfClip = 0x28 / 4;
constexpr int kLineVisible = 0x08 / 4, kLineClear = 0x0c / 4, kLineAdd = 0x10 / 4, kLineClip = 0x1c / 4, kLineToBack = 0x24 / 4;
constexpr int kTextVisible = 0x08 / 4, kTextPosition = 0x10 / 4, kTextSet = 0x18 / 4, kTextColour = 0x38 / 4, kTextClip = 0x40 / 4;

using Fn1 = void*(__fastcall*)(void*, void*, const void*);
using FnPtrPtr = void(__fastcall*)(void*, void*, void**);
using FnParse = int(__fastcall*)(void*, void*, void*, void*, const wchar_t*);
using FnInt = void(__fastcall*)(void*, void*, int);
using FnInt2 = void(__fastcall*)(void*, void*, int, int);
using FnPtr = void(__fastcall*)(void*, void*, const void*);
using FnVoid = void(__fastcall*)(void*, void*);

HMODULE dsp_module() { return GetModuleHandleW(L"DisplayManagerDX10.dll"); }

}  // namespace

bool available() {
    static int state = 0;  // 0 unchecked, 1 ok, -1 not the analysed build
    HMODULE m = dsp_module();
    if (!m) return false;  // not loaded yet: ask again later
    if (state == 0) state = is_expected_build(m, kDspStamp, kDspSize, "DisplayManagerDX10.dll") ? 1 : -1;
    return state == 1;
}

bool is_service(void* svc) {
    HMODULE m = dsp_module();
    return svc && m && available() && *static_cast<void**>(svc) == at_rva(m, kDspVtableRva);
}

// Both go through one function each so a live byte-order swap is a one-line change here. The game's line pass reads the
// red byte from bits 16..23, and its text colour comes from the same ini packing; the top byte is never read. A text
// colour byte of 0 is lifted to 1, as the game's own style parser does.
uint32_t line_colour(uint32_t rgb) { return rgb & 0x00ffffffu; }

uint32_t text_colour(uint32_t rgb) {
    uint32_t c = rgb & 0x00ffffffu;
    for (int shift = 0; shift < 24; shift += 8)
        if (((c >> shift) & 0xffu) == 0) c |= 1u << shift;
    return c;
}

void* load_surface(void* dsp, const wchar_t* file) { return reinterpret_cast<Fn1>(vtable_slot(dsp, kLoadSurface))(dsp, nullptr, file); }
void destroy_surface(void* dsp, void** s) { reinterpret_cast<FnPtrPtr>(vtable_slot(dsp, kDestroySurface))(dsp, nullptr, s); }
void* create_text(void* dsp, const TextStyle* style) { return reinterpret_cast<Fn1>(vtable_slot(dsp, kCreateText))(dsp, nullptr, style); }
void destroy_text(void* dsp, void** t) { reinterpret_cast<FnPtrPtr>(vtable_slot(dsp, kDestroyText))(dsp, nullptr, t); }
void* create_line(void* dsp) { return reinterpret_cast<Fn1>(vtable_slot(dsp, kCreateLine))(dsp, nullptr, nullptr); }
void destroy_line(void* dsp, void** l) { reinterpret_cast<FnPtrPtr>(vtable_slot(dsp, kDestroyLine))(dsp, nullptr, l); }

bool parse_text_style(void* dsp, TextStyle* out, void* ini, const wchar_t* section) {
    return reinterpret_cast<FnParse>(vtable_slot(dsp, kParseTextStyle))(dsp, nullptr, out, ini, section) != 0;
}

void surface_visible(void* s, bool on) { reinterpret_cast<FnInt>(vtable_slot(s, kSurfVisible))(s, nullptr, on ? 1 : 0); }
void surface_position(void* s, int x, int y) { reinterpret_cast<FnInt2>(vtable_slot(s, kSurfPosition))(s, nullptr, x, y); }
void surface_size(void* s, int w, int h) { reinterpret_cast<FnInt2>(vtable_slot(s, kSurfSize))(s, nullptr, w, h); }
void surface_clip(void* s, const Rect& r) { reinterpret_cast<FnPtr>(vtable_slot(s, kSurfClip))(s, nullptr, &r); }

void line_visible(void* l, bool on) { reinterpret_cast<FnInt>(vtable_slot(l, kLineVisible))(l, nullptr, on ? 1 : 0); }
void line_clear(void* l) { reinterpret_cast<FnVoid>(vtable_slot(l, kLineClear))(l, nullptr); }
void line_add(void* l, const Segment& seg) { reinterpret_cast<FnPtr>(vtable_slot(l, kLineAdd))(l, nullptr, &seg); }
void line_clip(void* l, const Rect& r) { reinterpret_cast<FnPtr>(vtable_slot(l, kLineClip))(l, nullptr, &r); }
void line_to_back(void* l) { reinterpret_cast<FnVoid>(vtable_slot(l, kLineToBack))(l, nullptr); }

void text_visible(void* t, bool on) { reinterpret_cast<FnInt>(vtable_slot(t, kTextVisible))(t, nullptr, on ? 1 : 0); }
void text_position(void* t, int x, int y) { reinterpret_cast<FnInt2>(vtable_slot(t, kTextPosition))(t, nullptr, x, y); }
void text_set(void* t, const wchar_t* text) { reinterpret_cast<FnPtr>(vtable_slot(t, kTextSet))(t, nullptr, text); }
void text_colour_set(void* t, uint32_t rgb) { reinterpret_cast<FnInt>(vtable_slot(t, kTextColour))(t, nullptr, static_cast<int>(text_colour(rgb))); }
void text_clip(void* t, const Rect& r) { reinterpret_cast<FnPtr>(vtable_slot(t, kTextClip))(t, nullptr, &r); }

}  // namespace LazyWorks::SF2Patch::hooks::dsp
