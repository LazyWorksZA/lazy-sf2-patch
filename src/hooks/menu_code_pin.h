#pragma once
// The DLL's choice of whether to pin itself when it first serves as menu code.
// winmm.dll pins: it is never unloaded. The netcode DLL (built with LAZYSF2_NO_MENU_CODE_PIN) does not: a permanent pin
// would stop it from ever unloading. There the menu system's own reference (taken before InitMenuCode, dropped after
// ExitMenuCode) and the unloader (netdll_unload.h: it counts open screens and keeps the image until the last
// ExitMenuCode has returned, with its own references on top) hold the image instead.
#include <windows.h>

namespace LazyWorks::SF2Patch::hooks {

#ifdef LAZYSF2_NO_MENU_CODE_PIN
inline constexpr bool kPinMenuCodeModule = false;
#else
inline constexpr bool kPinMenuCodeModule = true;
#endif

/// <summary>Pins the module that holds `anchor` for the rest of the process. True on success.</summary>
inline bool pin_module_of(const void* anchor) {
    HMODULE self = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, static_cast<LPCWSTR>(anchor), &self) != 0;
}

}  // namespace LazyWorks::SF2Patch::hooks
