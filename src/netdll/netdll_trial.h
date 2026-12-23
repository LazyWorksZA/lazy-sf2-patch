#pragma once
// The trial hooks of 05-split.md section 10 item 4: two pass-through hooks, made from inside the module-load notification
// (the loader lock is held) in modules that load after the Multiplayer button, on functions that neither winmm.dll nor
// multiplayer nor the Tacview exporter hooks. Step 15 deletes this file and netdll_trial.cpp.
// FlightEngine.dll +0x2de0 registers the flight's keyboard commands once per flight load; SingleMission.dll +0x24130 looks up the
// mission code's services once per mission start (lazy-sf2-recon: kb/netcode-dll-seams.md).
#include <cstdint>
#include <cstring>

#include "netdll_modules.h"

namespace LazyWorks::SF2Patch::netdll::trial {

/// <summary>
/// A target: a function of no arguments (cdecl) that starts with "mov ecx, [global]" and "mov eax, [ecx]". The global's address
/// in the code moves with the load base, so the check recomputes it.
/// </summary>
struct Target {
    const wchar_t* module;
    std::uint32_t stamp, size, rva;
    unsigned char head[8];        // the first bytes; the operand at offset 2 is not compared as it stands
    std::uint32_t global_rva;     // RVA of the global the operand names
};

inline constexpr Target kTargets[] = {
    {L"FlightEngine.dll", 0x51d22073, 0x34000, 0x2de0, {0x8b, 0x0d, 0, 0, 0, 0, 0x8b, 0x01}, 0x2d568},
    {L"SingleMission.dll", 0x51d220e5, 0xc1000, 0x24130, {0x8b, 0x0d, 0, 0, 0, 0, 0x8b, 0x01}, 0xb5bc0},
};

enum class Prologue { Match, AlreadyHooked, Unexpected };

/// <summary>Judges the first bytes at a target of the image loaded at base: a jump means somebody hooked it already.</summary>
inline Prologue check_prologue(const unsigned char* p, const void* base, const Target& t) {
    if (!p) return Prologue::Unexpected;
    if (p[0] == 0xE9) return Prologue::AlreadyHooked;
    if (std::memcmp(p, t.head, 2) != 0 || std::memcmp(p + 6, t.head + 6, 2) != 0) return Prologue::Unexpected;
    std::uint32_t operand = 0;
    std::memcpy(&operand, p + 2, 4);
    const std::uint32_t expected = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(base)) + t.global_rva;
    return operand == expected ? Prologue::Match : Prologue::Unexpected;
}

/// <summary>The closing words of the hook line: where the hook was made from.</summary>
constexpr const char* origin_note(LoadOrigin o) { return o == LoadOrigin::Notification ? "from the notification" : "from the scan"; }

/// <summary>Adds the trial handlers for the modules of kTargets. The hooks go through hooks; a detour holds a guard from counter.</summary>
void register_trial(ModuleHandlers& handlers, HookTable& hooks, HookCounter& counter);

}  // namespace LazyWorks::SF2Patch::netdll::trial
