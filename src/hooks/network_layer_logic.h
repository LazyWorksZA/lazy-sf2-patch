#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The ini text of StrikeFighters2.ini bytes: UTF-16 LE with a BOM, UTF-8 with a BOM, else each byte as one character (the
/// key and its value are ASCII, so nothing else matters here). Empty for no bytes.</summary>
inline std::wstring network_layer_ini_text(const std::vector<uint8_t>& bytes) {
    std::wstring out;
    if (bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) {
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) out += static_cast<wchar_t>(bytes[i] | (bytes[i + 1] << 8));
        return out;
    }
    size_t from = (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) ? 3 : 0;
    for (size_t i = from; i < bytes.size(); ++i) out += static_cast<wchar_t>(bytes[i]);
    return out;
}

namespace network_layer_detail {

inline wchar_t fold(wchar_t c) { return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c; }

inline bool equals_nocase(const std::wstring& a, const wchar_t* b) {
    size_t i = 0;
    for (; i < a.size() && b[i]; ++i) {
        if (fold(a[i]) != fold(b[i])) return false;
    }
    return i == a.size() && !b[i];
}

inline std::wstring trim(const std::wstring& s, const wchar_t* set) {
    const size_t b = s.find_first_not_of(set);
    if (b == std::wstring::npos) return {};
    return s.substr(b, s.find_last_not_of(set) + 1 - b);
}

}  // namespace network_layer_detail

/// <summary>[System] NetworkLayerDLL of the ini text: `found` false when the key is not there (first one wins, like
/// GetPrivateProfileString and the installer), else its value up to the end of the line, not trimmed.</summary>
struct NetworkLayerKey {
    bool found = false;
    std::wstring value;
};

inline NetworkLayerKey network_layer_key(const std::wstring& ini) {
    using namespace network_layer_detail;
    bool in_system = false;
    for (size_t p = 0; p < ini.size();) {
        size_t eol = ini.find_first_of(L"\r\n", p);
        if (eol == std::wstring::npos) eol = ini.size();
        const std::wstring line = ini.substr(p, eol - p);
        p = eol;
        while (p < ini.size() && (ini[p] == L'\r' || ini[p] == L'\n')) ++p;
        const size_t first = line.find_first_not_of(L" \t");
        if (first == std::wstring::npos) continue;
        if (line[first] == L'[') {
            const size_t close = line.find(L']', first);
            if (close != std::wstring::npos) in_system = equals_nocase(trim(line.substr(first + 1, close - first - 1), L" \t"), L"System");
            continue;
        }
        if (!in_system) continue;
        const size_t eq = line.find(L'=', first);
        if (eq == std::wstring::npos) continue;
        if (equals_nocase(trim(line.substr(first, eq - first), L" \t"), L"NetworkLayerDLL")) return {true, line.substr(eq + 1)};
    }
    return {};
}

/// <summary>Whether a NetworkLayerDLL value names the mod's netcode DLL. The rule of ModInstaller.NetKeyIsOurs and
/// Test-NetKeyIsOurs (scripts\common.ps1), which write the bare value `LazySF2PatchNet`: trim spaces, keep what follows the last
/// \ or /, then LazySF2PatchNet or LazySF2PatchNet.dll in any case.</summary>
inline bool network_layer_value_is_ours(const std::wstring& value) {
    using namespace network_layer_detail;
    std::wstring v = trim(value, L" ");
    const size_t slash = v.find_last_of(L"\\/");
    if (slash != std::wstring::npos) v.erase(0, slash + 1);
    return equals_nocase(v, L"LazySF2PatchNet") || equals_nocase(v, L"LazySF2PatchNet.dll");
}

/// <summary>Whether [System] NetworkLayerDLL of the StrikeFighters2.ini text names the mod's netcode DLL.</summary>
inline bool network_layer_names_us(const std::wstring& ini) {
    const NetworkLayerKey k = network_layer_key(ini);
    return k.found && network_layer_value_is_ours(k.value);
}

/// <summary>Whether the Multiplayer button shows on the main menu, and when it does not, why (the line the mod logs).</summary>
struct NetworkGate {
    bool show = false;
    std::string reason;
};

/// <summary>The Multiplayer button's gate: the ini was readable, its key names the netcode DLL, and Core\LazySF2PatchNet.dll and
/// Menu\LazySF2PatchLobby.cat exist. The reasons are checked in that order.</summary>
inline NetworkGate network_gate(bool ini_readable, const std::wstring& ini, bool net_dll_present, bool cat_present) {
    using namespace network_layer_detail;
    if (!ini_readable) return {false, "StrikeFighters2.ini could not be read"};
    const NetworkLayerKey k = network_layer_key(ini);
    if (!k.found) return {false, "NetworkLayerDLL is not set"};
    const std::wstring v = trim(k.value, L" \t");
    if (v.empty()) return {false, "NetworkLayerDLL is empty"};
    if (!network_layer_value_is_ours(k.value)) {
        std::string shown;
        for (wchar_t c : v.substr(0, 80)) shown += (c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '?';
        return {false, "NetworkLayerDLL names another DLL (" + shown + ")"};
    }
    if (!net_dll_present) return {false, "Core\\LazySF2PatchNet.dll is missing"};
    if (!cat_present) return {false, "Menu\\LazySF2PatchLobby.cat is missing"};
    return {true, {}};
}

/// <summary>Says whether a gate result is news: true for the first one and each time the reason differs from the one before.</summary>
class NetworkGateLog {
public:
    bool changed(const std::string& reason) {
        if (have_ && reason == last_) return false;
        have_ = true;
        last_ = reason;
        return true;
    }

private:
    bool have_ = false;
    std::string last_;
};

}  // namespace LazyWorks::SF2Patch::hooks
