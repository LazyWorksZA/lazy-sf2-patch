#pragma once
// The developer probe's output folder (LAZYSF2_PROBE_DIR). Part of lazysf2_shared: each DLL has its own copy and reads
// the variable itself on first use.
#include <string>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>
/// The probe's output directory (LAZYSF2_PROBE_DIR, validated), or nullptr when the probe is off. The first call from
/// any thread reads and validates the variable (and logs the result once); later calls return the same pointer.
/// </summary>
const wchar_t* probe_output_dir();

/// <summary>
/// True if value is an absolute path of an existing directory that is not game_dir or inside it; out gets the full path
/// without a trailing separator.
/// </summary>
bool probe_dir_valid(const wchar_t* value, const std::wstring& game_dir, std::wstring& out);

}  // namespace LazyWorks::SF2Patch::hooks
