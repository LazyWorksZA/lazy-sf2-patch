#pragma once
// The netcode DLL's own singletons, defined in netdll_main.cpp, for its other source files (the menu-code exports).
#include "netdll_modules.h"
#include "netdll_unload.h"

namespace LazyWorks::SF2Patch::netdll {
HookCounter& counter();
Unloader& unloader();
}  // namespace LazyWorks::SF2Patch::netdll
