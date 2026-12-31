#pragma once
#include <windows.h>

/// <summary>
/// Stand-ins for the two functions that the static C++ library imports from kernel32 and Windows 7 does not have.
/// win7_import_slots.asm puts them in the import slots, so the DLL no longer imports the real ones.
/// </summary>
namespace LazyWorks::SF2Patch::win7 {

using PreciseTimeFn = void(WINAPI*)(LPFILETIME);
using CreateFile2Fn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, DWORD, LPCREATEFILE2_EXTENDED_PARAMETERS);

/// <param name="real">The function in this PC's kernel32, or null where Windows does not have it.</param>
void precise_time(PreciseTimeFn real, FILETIME* out);

/// <param name="real">The function in this PC's kernel32, or null where Windows does not have it.</param>
HANDLE create_file2(CreateFile2Fn real, LPCWSTR name, DWORD access, DWORD share, DWORD disposition,
                    const CREATEFILE2_EXTENDED_PARAMETERS* extra);

}  // namespace LazyWorks::SF2Patch::win7
