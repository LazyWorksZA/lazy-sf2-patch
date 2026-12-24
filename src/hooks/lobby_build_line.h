#pragma once
#include <cctype>
#include <string>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>
/// The log line of lobby_build_ok's decision. The netcode DLL says the lobby is available; winmm.dll speaks only of the
/// Multiplayer button's build check (it has no lobby, and the netcode DLL may be missing).
/// </summary>
inline std::string lobby_build_line(bool ok, const char* dll) {
    std::string name = dll;
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (name == "winmm.dll")
        return ok ? "menu: Multiplayer button: game build as expected"
                  : "menu: Multiplayer button: unexpected game build; the button stays hidden";
    return ok ? std::string("lobby: available (expected game build) in ") + dll
              : std::string("lobby: not available (unexpected build) in ") + dll + "; the Multiplayer button stays hidden";
}

}  // namespace LazyWorks::SF2Patch::hooks
