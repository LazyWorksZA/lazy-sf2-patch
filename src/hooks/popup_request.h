#pragma once
// Which of the briefing's popups was asked for, kept from open_popup to the popup's InitMenuCode (pure, unit tested). The menu code
// cannot tell the popups apart by probing items at Init: a request is the only reliable identity.
#include <cwchar>

#include "hooks/lobby_splice.h"

namespace LazyWorks::SF2Patch::hooks {

enum class PopupKind { None, Edit, Changes };

/// <summary>A popup screen is named once by open_popup (`request`) and taken once by the InitMenuCode of the screen that opens (`take`); a
/// second screen with nothing requested gets None (the caller closes it). `clear` drops a stale request (a new briefing, a refused open).</summary>
class PopupRequest {
public:
    PopupKind request(const wchar_t* name) {
        kind_ = name && std::wcscmp(name, kLobbyBriefPopup) == 0 ? PopupKind::Edit
                : name && std::wcscmp(name, kLobbyBriefChanges) == 0 ? PopupKind::Changes
                                                                       : PopupKind::None;
        return kind_;
    }
    PopupKind take() {
        const PopupKind k = kind_;
        kind_ = PopupKind::None;
        return k;
    }
    void clear() { kind_ = PopupKind::None; }
    PopupKind pending() const { return kind_; }

private:
    PopupKind kind_ = PopupKind::None;
};

}  // namespace LazyWorks::SF2Patch::hooks
