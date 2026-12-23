#pragma once
// Whether a developer probe tool (puppet, replay) is running. Multiplayer asks, the tools register: multiplayer reads no
// probe state. In lazysf2_shared, so each DLL has its own table. See lazy-sf2-recon: issues/netcode-dll/05-split.md, step 12.

namespace LazyWorks::SF2Patch::hooks {

using BusyCheck = bool (*)();

/// <summary>Registers a busy check; false if the table (4 entries) is full. Probe tools call it at load; the switch deletes them.</summary>
bool register_probe_busy(BusyCheck check);

/// <summary>A registered probe tool is running. Multiplayer refuses to start or join then; false when none registered.</summary>
bool probe_tool_busy();

}  // namespace LazyWorks::SF2Patch::hooks
