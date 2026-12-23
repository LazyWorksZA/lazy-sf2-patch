#pragma once
#include <string>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The log line of lobby_build_ok's decision, naming the DLL that took it (winmm.dll and the netcode DLL each decide for themselves).</summary>
inline std::string lobby_build_line(bool ok, const char* dll) {
    return ok ? std::string("lobby: available (expected game build) in ") + dll
              : std::string("lobby: not available (unexpected build) in ") + dll + "; the Multiplayer button stays hidden";
}

}  // namespace LazyWorks::SF2Patch::hooks
