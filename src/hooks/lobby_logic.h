#pragma once
// Lobby decisions with no game calls (unit tested): the address field and the callsign sent on the wire.
#include <cstdint>
#include <cstdio>
#include <string>

#include "net/client_logic.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Whether a client in the lobby follows the host's Launch now: the host is flying, this Launch has not been flown yet,
/// and this pilot is Ready with a seat for the mission the host has. One rule for the join screen and the brief screen.</summary>
inline bool launch_follow_due(uint32_t launch_seq, uint32_t flown, bool ready, int you, uint32_t ready_mission, uint32_t mission_id) {
    return (launch_seq & net::kLaunchFlying) && (launch_seq & ~net::kLaunchFlying) != flown && ready && you >= 0 &&
           ready_mission == mission_id;
}

/// <summary>The UDP port the lobby hosts on, and joins when the address names none.</summary>
inline constexpr uint16_t kLobbyPort = 7777;

/// <summary>
/// The Address field as host and port: "host" or "host:port", the host a numeric IPv4 address or a name, the port
/// kLobbyPort when missing. False for anything else (spaces, non-ASCII, a bad port).
/// </summary>
inline bool parse_lobby_address(const std::wstring& text, char* host, size_t cap, uint16_t* port) {
    std::string a;
    for (wchar_t c : text) {
        if (c <= 0x20 || c > 0x7e) return false;
        a += static_cast<char>(c);
    }
    if (a.empty() || a.size() > 70) return false;
    const size_t colon = a.find(':');
    if (colon == std::string::npos) a += ":" + std::to_string(kLobbyPort);
    return net::client_logic::parse_connect_spec(a.c_str(), host, cap, port);
}

/// <summary>The callsign for the wire: printable ASCII only (others dropped), at most 15 characters, else fallback.</summary>
inline std::string lobby_callsign(const std::wstring& text, const char* fallback) {
    std::string out;
    for (wchar_t c : text) {
        if (out.size() == 15) break;
        if (c >= 0x20 && c <= 0x7e) out += static_cast<char>(c);
    }
    const size_t first = out.find_first_not_of(' ');
    if (first == std::string::npos) return fallback;
    out.erase(0, first);
    out.erase(out.find_last_not_of(' ') + 1);
    return out;
}

/// <summary>The callsign in a pilot record (PilotData\PilotNNN.plt): a wide string of at most 64 characters at
/// +0x90, after the picture name at +0x10 (see lazy-sf2-recon: recon-notes §28). Empty if the record is too short, the
/// field has no terminator, or either field does not hold printable text.</summary>
inline std::wstring plt_callsign(const uint8_t* d, size_t n) {
    constexpr size_t kField = 64, kPicture = 0x10, kCallsign = 0x90;
    if (!d || n < kCallsign + kField * 2) return {};
    auto field = [&](size_t off, std::wstring* out) {
        for (size_t i = 0; i < kField; ++i) {
            const wchar_t c = static_cast<wchar_t>(d[off + 2 * i] | (d[off + 2 * i + 1] << 8));
            if (c == 0) return true;
            if (c < 0x20) return false;
            *out += c;
        }
        return false;  // no terminator in the field
    };
    std::wstring picture, callsign;
    if (!field(kPicture, &picture) || picture.empty() || !field(kCallsign, &callsign)) return {};
    return callsign;
}

/// <summary>The connect screen's refusal for a host of another protocol version; null when host is ours or was not seen (0).</summary>
inline const wchar_t* version_refusal_text(uint8_t host, uint8_t ours) {
    if (host == 0 || host == ours) return nullptr;
    return host > ours ? L"Cannot connect: the host has a newer version of the mod."
                       : L"Cannot connect: the host has an older version of the mod.";
}

}  // namespace LazyWorks::SF2Patch::hooks
