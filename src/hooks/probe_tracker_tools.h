#pragma once
// The probe's tracker-based developer tools (probe_tracker_tools.cpp). Step 15 of the netcode DLL split deletes this
// header, its .cpp and the three calls in probe_hooks.cpp.
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Starts the tools once the aircraft tracker is active (does nothing before, or when the probe is off).</summary>
void probe_tracker_tools_on_modules_loaded();
/// <summary>Hotkey thread: runs the tracker-based actions in fired (probe_keys_poll's mask); ignored until the tools are started.</summary>
void probe_tracker_tools_poll(uint32_t fired);
/// <summary>DLL detach: waits at most 1 s for an automatic snapshot's writer thread, then leaves it.</summary>
void probe_tracker_tools_shutdown();

}  // namespace LazyWorks::SF2Patch::hooks
