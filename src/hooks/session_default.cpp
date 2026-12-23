// The default session provider: asks the netcode DLL (Core\LazySF2PatchNet.dll), which owns multiplayer.
#include "hooks/hooks.h"
#include "hooks/session_netdll.h"
#include "hooks/session_probe.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {
SessionLookupCache g_cache;
}

bool default_session_provider() { return netdll_session_live_at(L"LazySF2PatchNet.dll", GetTickCount64(), g_cache); }

}  // namespace LazyWorks::SF2Patch::hooks
