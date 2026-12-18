#pragma once

#include <string>

// Minimal thread-safe logger. Writes lazysf2.log next to our DLL (the game folder).
namespace LazyWorks::SF2Patch::log {

/// <summary>
/// Opens the log. Without a name: lazysf2.log next to this DLL. With a name: that file in the folder of the exe
/// (for a DLL the game loads from a subfolder).
/// </summary>
void open(const wchar_t* name = nullptr);
void close();

/// <summary>module_path with its file name replaced by name (just name if module_path has no folder).</summary>
std::wstring log_file_path(const std::wstring& module_path, const wchar_t* name);
void write(const char* fmt, ...);

/// <summary>
/// Returns path with a leading %USERPROFILE% directory replaced by the literal text "%USERPROFILE%",
/// so log lines don't expose the player's profile path.
/// </summary>
std::wstring log_path(const std::wstring& path);

}  // namespace LazyWorks::SF2Patch::log

#define LOG(...) ::LazyWorks::SF2Patch::log::write(__VA_ARGS__)
