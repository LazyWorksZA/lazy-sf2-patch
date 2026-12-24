// The Multiplayer button splice for MAINSCREEN.INI: winmm shows the stock button where multiplayer is installed.
#include "hooks/ini_edit.h"
#include "hooks/lobby_splice.h"

#include <utility>

namespace LazyWorks::SF2Patch::hooks {

using ini_edit::lower;
using ini_edit::section_range;
using ini_edit::set_key;

bool splice_main_screen_button(std::wstring& text) {
    std::wstring t = text;
    size_t b = 0, e = 0;
    if (!section_range(t, L"MultiplayerHotspot", b, e)) return false;
    if (lower(t.substr(b, e - b)).find(L"destinationmenu=" + lower(kLobbyScreen)) == std::wstring::npos) return false;
    set_key(t, b, e, L"Active", L"TRUE");
    set_key(t, b, e, L"Enabled", L"TRUE");
    // In the large style of the three above it, one more of their steps (74) below Campaign (790,404); Pilot Record
    // and Options move down so their spacing stays even above EXIT, which stays at (894,654).
    set_key(t, b, e, L"TextSetting", L"MainMenuText");
    set_key(t, b, e, L"TextPosition", L"790,478");
    for (const auto& [name, pos] : {std::pair{L"PilotRecordHotspot", L"790,545"}, std::pair{L"OptionsHotspot", L"790,600"}}) {
        if (section_range(t, name, b, e)) set_key(t, b, e, L"TextPosition", pos);
    }
    text = std::move(t);
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
