#pragma once
// Pure text edit of OptionsScreen.ini for the Tacview Recording row on the Gameplay page (no game calls, unit tested).
#include <string>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Keys answered by the text hook (see menu_hooks.cpp).</summary>
inline constexpr wchar_t kTacviewLabelKey[] = L"TXT_LAZY_TACVIEW_RECORDING";
inline constexpr wchar_t kTacviewInfoKey[] = L"TXT_LAZY_TACVIEW_INFO";
inline constexpr wchar_t kHudClipLabelKey[] = L"TXT_LAZY_HUD_CLIP";
inline constexpr wchar_t kHudClipInfoKey[] = L"TXT_LAZY_HUD_CLIP_INFO";
inline constexpr wchar_t kSmartScalingLabelKey[] = L"TXT_LAZY_SMART_SCALING";
inline constexpr wchar_t kSmartScalingInfoKey[] = L"TXT_LAZY_SMART_SCALING_INFO";

/// <summary>
/// Adds the Tacview Recording, HUD Clip and Smart Scaling rows at the bottom of [GameplayOptionsSubMenu], as the next six
/// free MenuItem IDs (list then text for each). Returns the Tacview list's control ID (its text is +1, the HUD Clip list
/// +2, its text +3, the Smart Scaling list +4, its text +5), or 0 and leaves `text` untouched if the file is not as
/// expected or already carries the row.
/// </summary>
int splice_gameplay_row(std::wstring& text);

}  // namespace LazyWorks::SF2Patch::hooks
