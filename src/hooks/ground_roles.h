// The game's GroundObjectRole per ground object name, for the Tacview Type tags. Game thread only.
#pragma once

namespace LazyWorks::SF2Patch::hooks {

/// <summary>
/// The SF2 GroundObjectRole (upper case, for example "TANK") of a ground object or placed target, or "". Reads the
/// object's ini and its data ini once per name and recording, misses included. Game thread only: no locking. The
/// returned pointer is valid until ground_roles_reset().
/// </summary>
const char* ground_role(const char* sf2_name);

/// <summary>Clears the cache and the counters, and asks the shell for the data folder again. At recording start.</summary>
void ground_roles_reset();

/// <summary>Logs the counters once: names looked up, names with a role, time spent reading. At recording stop.</summary>
void ground_roles_log();

}  // namespace LazyWorks::SF2Patch::hooks
