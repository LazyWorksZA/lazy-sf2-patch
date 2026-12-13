#pragma once
// Aircraft Draw Range in the renderer: aircraft are drawn out to 40 km. See smart_scale.cpp.
#include <windows.h>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Pre-check detour, after the stock call: notes an airframe model (caller AircraftObject.dll +0x450eb) and queues it for the far draw when it is past the foreground far plane. Does nothing unless Aircraft Draw Range is Extended.</summary>
void smart_note_precheck(const void* model, const void* ret, float d2, float fg_far, unsigned frame);

/// <summary>1 to force the pre-check to accept an aircraft model inside 40 km, -1 for no opinion.</summary>
int smart_precheck_override(const void* model, float d2, float fg_far, unsigned frame);

/// <summary>LOD select detour, after the stock call: gives an aircraft the stock select culled (LOD -1) inside 40 km its last LOD. True if it did.</summary>
bool smart_lod_override(void* model, unsigned frame);

/// <summary>End of the background terrain draw: draws the queued far aircraft through the game's model draw, then clears the list after the main view.</summary>
void smart_background_draw(unsigned frame);

/// <summary>Terrain teardown: logs the flight's far draw counts once (when the setting was Extended) and resets them.</summary>
void smart_flight_end();

/// <summary>The caller checked the GraphicsEngineDX10.dll build. Returns an MH_STATUS (0 = OK).</summary>
int smart_create_gfx_hooks(HMODULE gfx);
void smart_queue_gfx_hooks(HMODULE gfx);
void smart_remove_gfx_hooks(HMODULE gfx);

}  // namespace LazyWorks::SF2Patch::hooks
