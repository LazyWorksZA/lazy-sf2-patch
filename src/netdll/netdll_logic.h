#pragma once

#include <cstdint>
#include <cstdio>
#include <cwctype>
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

/// <summary>The lobby archive in the install: Menu\LazySF2PatchLobby.cat next to the exe; empty when the exe path has no folder.</summary>
inline std::wstring lobby_cat_path_for_exe(const std::wstring& exe) {
    const size_t slash = exe.find_last_of(L'\\');
    if (slash == std::wstring::npos) return {};
    return exe.substr(0, slash + 1) + L"Menu\\LazySF2PatchLobby.cat";
}

/// <summary>The game modules multiplayer will need: the targets of its hooks (src/hooks, 05-split.md section 3.1). Each gets a log-only handler.</summary>
inline constexpr const wchar_t* kGameModules[] = {
    L"MenuSystem.dll", L"SingleMission.dll", L"SingleMissionScreen.dll", L"MissionEditor.dll", L"ObjectManager.dll",
    L"AircraftObject.dll", L"MissileObject.dll", L"GroundObject.dll", L"GroundMobileObject.dll", L"NavalObject.dll",
    L"AircraftFormation.dll", L"GroundFormation.dll", L"FlightEngine.dll",
};

/// <summary>The file part of a module name or path, in lower case.</summary>
inline std::wstring module_file_lower(const std::wstring& name) {
    const size_t slash = name.find_last_of(L"\\/");
    std::wstring f = slash == std::wstring::npos ? name : name.substr(slash + 1);
    for (auto& c : f) c = static_cast<wchar_t>(std::towlower(c));
    return f;
}

/// <summary>True if name (a file name or a path, any case) is one of kGameModules.</summary>
inline bool is_game_module(const std::wstring& name) {
    const std::wstring f = module_file_lower(name);
    for (const wchar_t* m : kGameModules)
        if (module_file_lower(m) == f) return true;
    return false;
}

inline std::string ascii_only(const std::wstring& s) {
    std::string out;
    for (wchar_t c : s) out += c < 0x80 ? static_cast<char>(c) : '?';
    return out;
}

/// <summary>"netdll: module loaded Name.dll at 0x0d0f0000": the log-only handler's line.</summary>
inline std::string module_loaded_line(const std::wstring& name, const void* base) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%08x", static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(base)));
    return "netdll: module loaded " + ascii_only(name) + " at " + buf;
}

/// <summary>One frame of the stack trace ExitDLL logs once per process: "netdll: ExitDLL stack 03 MenuSystem.dll+0xd9e0".</summary>
inline std::string stack_frame_line(int index, const std::string& module, unsigned rva) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "netdll: ExitDLL stack %02d ", index);
    char tail[24];
    std::snprintf(tail, sizeof(tail), "+0x%x", rva);
    return std::string(buf) + (module.empty() ? "?" : module) + tail;
}

enum class CatEvent { Mounted, Missing, Failed, Removed };

/// <summary>The log line for mounting or removing the lobby archive.</summary>
inline std::string cat_line(CatEvent e, const std::wstring& path) {
    const std::string p = ascii_only(path);
    switch (e) {
        case CatEvent::Mounted: return "netdll: lobby cat mounted: " + p;
        case CatEvent::Missing: return "netdll: lobby cat not mounted (file not found): " + p;
        case CatEvent::Failed: return "netdll: lobby cat not mounted (file manager call failed): " + p;
        case CatEvent::Removed: return "netdll: lobby cat removed: " + p;
    }
    return {};
}

}  // namespace LazyWorks::SF2Patch::netdll
