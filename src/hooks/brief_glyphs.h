#pragma once
// The brief screen's non-ASCII glyphs, chosen in one place. The game draws menu text in its own font: if a live check shows it lacks
// a glyph, set kFontHasGlyphs to false and every user falls back to plain characters.
namespace LazyWorks::SF2Patch::brief {

inline constexpr bool kFontHasGlyphs = true;
// The live check (2026-12-05) showed the game font has no up/down triangles or en dash: these three are always the ASCII fallbacks.
inline constexpr const wchar_t* kUp = L"^";            // scroll up; also "later" in time shifts
inline constexpr const wchar_t* kDown = L"v";          // scroll down; "earlier"
inline constexpr const wchar_t* kEllipsis = kFontHasGlyphs ? L"\u2026" : L"...";    // where fit_text cuts
inline constexpr const wchar_t* kReadyOn = kFontHasGlyphs ? L"Ready \u2713" : L"[Ready]";  // the Ready button once pressed
inline constexpr const wchar_t* kArrow = kFontHasGlyphs ? L"\u2192" : L"->";        // "294 -> 180" in the change banner
inline constexpr const wchar_t* kRangeDash = L"-";     // "1-7 of 9"

}  // namespace LazyWorks::SF2Patch::brief
