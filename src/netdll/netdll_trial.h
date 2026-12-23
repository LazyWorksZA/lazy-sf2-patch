#pragma once
// The trial hook of 05-split.md section 10 item 4: one pass-through hook, made from inside the module-load notification, on a
// function that neither winmm.dll nor multiplayer hooks. Step 15 deletes this file and netdll_trial.cpp.
// The function: the object DLL's own initialiser, called once per load by the object manager (lazy-sf2-recon: kb/netcode-dll-seams.md).
#include <cstdint>
#include <cstring>

#include "netdll_modules.h"

namespace LazyWorks::SF2Patch::netdll::trial {

inline constexpr const wchar_t* kModule = L"WreckObject.dll";
inline constexpr std::uint32_t kStamp = 0x51d220ee, kSize = 0x22000, kRva = 0x1430;
inline constexpr unsigned char kPrologue[8] = {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x50, 0x68};

/// <summary>True if p holds the first bytes of the function as the July 2013 build has them (not patched by anyone).</summary>
inline bool prologue_matches(const unsigned char* p) { return p && std::memcmp(p, kPrologue, sizeof(kPrologue)) == 0; }

/// <summary>Adds the trial's handler for kModule. The hook goes through hooks; a detour holds a guard from counter.</summary>
void register_trial(ModuleHandlers& handlers, HookTable& hooks, HookCounter& counter);

}  // namespace LazyWorks::SF2Patch::netdll::trial
