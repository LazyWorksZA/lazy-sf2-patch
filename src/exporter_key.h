#pragma once

#include <string>
#include <string_view>

namespace LazyWorks::SF2Patch {

/// Name of our Tacview exporter DLL, as written to the ExporterDLL key.
inline constexpr wchar_t kExporterName[] = L"LazySF2PatchTacview";

enum class ExporterKey { SetOurs, AlreadyOurs, Taken };

namespace exporter_key_detail {

inline std::wstring_view trim_spaces(std::wstring_view s) {
    while (!s.empty() && s.front() == L' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == L' ') s.remove_suffix(1);
    return s;
}

inline bool equals_ascii_nocase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t x = a[i], y = b[i];
        if (x >= L'A' && x <= L'Z') x = static_cast<wchar_t>(x + (L'a' - L'A'));
        if (y >= L'A' && y <= L'Z') y = static_cast<wchar_t>(y + (L'a' - L'A'));
        if (x != y) return false;
    }
    return true;
}

}  // namespace exporter_key_detail

/// True if the value names our exporter: the bare name, with .dll, or a path to either.
inline bool exporter_key_is_ours(std::wstring_view value) {
    using namespace exporter_key_detail;
    value = trim_spaces(value);
    const size_t slash = value.find_last_of(L"\\/");
    if (slash != std::wstring_view::npos) value.remove_prefix(slash + 1);
    const std::wstring_view name = kExporterName;
    return equals_ascii_nocase(value, name) ||
           (value.size() == name.size() + 4 &&
            equals_ascii_nocase(value.substr(0, name.size()), name) &&
            equals_ascii_nocase(value.substr(name.size()), L".dll"));
}

/// What to do with the ExporterDLL key, given its current value (empty if missing).
inline ExporterKey exporter_key_action(std::wstring_view current) {
    if (exporter_key_detail::trim_spaces(current).empty()) return ExporterKey::SetOurs;
    return exporter_key_is_ours(current) ? ExporterKey::AlreadyOurs : ExporterKey::Taken;
}

/// The player's Options.ini from the profile folder and the exe path, without the shell (safe under the loader lock):
/// <profile>\Saved Games\ThirdWire\<exe name without extension>\Options.ini. Empty if either input is empty.
inline std::wstring early_options_ini_path(std::wstring_view profile, std::wstring_view exe_path) {
    while (!profile.empty() && (profile.back() == L'\\' || profile.back() == L'/')) profile.remove_suffix(1);
    const size_t slash = exe_path.find_last_of(L"\\/");
    if (slash != std::wstring_view::npos) exe_path.remove_prefix(slash + 1);
    const size_t dot = exe_path.find_last_of(L'.');
    if (dot != std::wstring_view::npos) exe_path = exe_path.substr(0, dot);
    if (profile.empty() || exe_path.empty()) return {};
    return std::wstring(profile) + L"\\Saved Games\\ThirdWire\\" + std::wstring(exe_path) + L"\\Options.ini";
}

}  // namespace LazyWorks::SF2Patch
