#pragma once
// The game's text service (ISystem tag "TXT", TextUSEnglish.dll), called without a hook: slots and the vtable check.
// See lazy-sf2-recon: kb/netcode-dll-seams.md R3.
#include <cstdint>
#include <cwchar>

namespace LazyWorks::SF2Patch::hooks {

inline constexpr unsigned long kTextTimestamp = 0x51d21fb5, kTextImageSize = 0x1e000;  // TextUSEnglish.dll
inline constexpr uintptr_t kTextVtableRva = 0x146a4;  // the service's vtable inside TextUSEnglish.dll (July 2013 build)
inline constexpr int kTextSlotLoad = 0;                // Load(file): loads a .str, reference counted
inline constexpr int kTextSlotRelease = 1;             // Release(file)
inline constexpr int kTextSlotGetText = 7;             // GetText(file, key)

/// <summary>`vtable` is the vtable of the service object, `base` the TextUSEnglish.dll image of the expected build.</summary>
inline bool text_service_vtable_ok(uintptr_t base, uintptr_t vtable) { return base != 0 && vtable == base + kTextVtableRva; }

/// <summary>GetText answers the key itself when the file is not loaded or the key is unknown: that is "not found" (null).</summary>
inline const wchar_t* game_text_answer(const wchar_t* text, const wchar_t* key) { return !text || std::wcscmp(text, key) == 0 ? nullptr : text; }

}  // namespace LazyWorks::SF2Patch::hooks
