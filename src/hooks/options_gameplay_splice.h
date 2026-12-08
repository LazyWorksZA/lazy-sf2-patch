#pragma once
// Pure text edit of OptionsScreen.ini for the Tacview Recording row on the Gameplay page (no game calls, unit tested).
#include <string>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Keys answered by the text hook (see menu_hooks.cpp).</summary>
inline constexpr wchar_t kTacviewLabelKey[] = L"TXT_LAZY_TACVIEW_RECORDING";
inline constexpr wchar_t kTacviewInfoKey[] = L"TXT_LAZY_TACVIEW_INFO";
inline constexpr wchar_t kHudClipLabelKey[] = L"TXT_LAZY_HUD_CLIP";
inline constexpr wchar_t kHudClipInfoKey[] = L"TXT_LAZY_HUD_CLIP_INFO";

/// <summary>
/// Adds the Tacview Recording and HUD Clip rows at the bottom of [GameplayOptionsSubMenu], as the next four free
/// MenuItem IDs (Tacview list, Tacview text, HUD Clip list, HUD Clip text). Returns the Tacview list's control ID (its
/// text is +1, the HUD Clip list +2, its text +3), or 0 and leaves `text` untouched if the file is not as
/// expected or already carries the row.
/// </summary>
int splice_gameplay_row(std::wstring& text);

}  // namespace LazyWorks::SF2Patch::hooks
