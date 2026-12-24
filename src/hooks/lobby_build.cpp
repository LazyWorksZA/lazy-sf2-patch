// lobby_build_ok: in lazysf2_shared, so winmm (the Multiplayer button) and multiplayer each have their own decision.
#include <windows.h>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/lobby_build_line.h"
#include "log.h"
#include "text_codec.h"

#include <string>

namespace LazyWorks::SF2Patch::hooks {

namespace {
constexpr DWORD kExeTimestamp = 0x51d22110, kExeImageSize = 0x62000;
constexpr DWORD kMnuTimestamp = 0x51d21fc1, kMnuImageSize = 0x41000;  // Core\MenuSystem.dll

/// <summary>The file name of the DLL this code is compiled into.</summary>
std::string own_dll_name() {
    HMODULE self = nullptr;
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&own_dll_name), &self) ||
        GetModuleFileNameW(self, path, MAX_PATH) >= MAX_PATH)
        return "this DLL";
    const std::wstring p = path;
    const std::wstring file = p.substr(p.find_last_of(L'\\') + 1);
    return text::wide_to_utf8(file);
}
}  // namespace

bool lobby_build_ok() {
    // Asked from the loading thread (module watch) and the menu thread: decided once, under a lock, as soon as
    // MenuSystem.dll is loaded (the decision holds for its later images: same build).
    static SRWLOCK lock = SRWLOCK_INIT;
    static int state = 0;  // 0 = undecided, 1 = ok, -1 = not available
    AcquireSRWLockExclusive(&lock);
    struct Unlock {
        ~Unlock() { ReleaseSRWLockExclusive(&lock); }
    } unlock;
    if (state != 0) return state > 0;
    HMODULE mnu = GetModuleHandleW(L"MenuSystem.dll");
    if (!mnu) return false;  // not loaded yet: decide on a later read
    state = -1;
    if (!is_expected_build(GetModuleHandleW(nullptr), kExeTimestamp, kExeImageSize, "StrikeFighters2.exe") ||
        !is_expected_build(mnu, kMnuTimestamp, kMnuImageSize, "MenuSystem.dll")) {
        LOG("%s", lobby_build_line(false, own_dll_name().c_str()).c_str());
        return false;
    }
    state = 1;
    LOG("%s", lobby_build_line(true, own_dll_name().c_str()).c_str());
    return true;
}

}  // namespace LazyWorks::SF2Patch::hooks
