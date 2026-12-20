#pragma once

#include <string>

namespace LazyWorks::SF2Patch::netdll {

enum class Event { InitDLL, ExitDLL, Unload };

/// <summary>The log line for a lifecycle event of the netcode DLL.</summary>
constexpr const char* event_line(Event e) {
    switch (e) {
        case Event::InitDLL: return "netdll: InitDLL";
        case Event::ExitDLL: return "netdll: ExitDLL";
        case Event::Unload: return "netdll: DLL_PROCESS_DETACH (unload)";
    }
    return "";
}

/// <summary>The netcode DLL's own log file: lazysf2-net.log in the exe's folder; empty when the exe path has no folder.</summary>
inline std::wstring log_path_for_exe(const std::wstring& exe) {
    const size_t slash = exe.find_last_of(L'\\');
    if (slash == std::wstring::npos) return {};
    return exe.substr(0, slash + 1) + L"lazysf2-net.log";
}

/// <summary>The lobby archive in the install: Menu\LazySF2PatchLobby.cat next to the exe; empty when the exe path has no folder.</summary>
inline std::wstring lobby_cat_path_for_exe(const std::wstring& exe) {
    const size_t slash = exe.find_last_of(L'\\');
    if (slash == std::wstring::npos) return {};
    return exe.substr(0, slash + 1) + L"Menu\\LazySF2PatchLobby.cat";
}

enum class CatEvent { Mounted, Missing, Failed, Removed };

/// <summary>The log line for mounting or removing the lobby archive.</summary>
inline std::string cat_line(CatEvent e, const std::wstring& path) {
    std::string p;
    for (wchar_t c : path) p += c < 0x80 ? static_cast<char>(c) : '?';
    switch (e) {
        case CatEvent::Mounted: return "netdll: lobby cat mounted: " + p;
        case CatEvent::Missing: return "netdll: lobby cat not mounted (file not found): " + p;
        case CatEvent::Failed: return "netdll: lobby cat not mounted (file manager call failed): " + p;
        case CatEvent::Removed: return "netdll: lobby cat removed: " + p;
    }
    return {};
}

}  // namespace LazyWorks::SF2Patch::netdll
