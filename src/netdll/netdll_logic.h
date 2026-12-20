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

}  // namespace LazyWorks::SF2Patch::netdll
