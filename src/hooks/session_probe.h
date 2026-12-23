#pragma once
// The seam between winmm and multiplayer: "is a network session live". See lazy-sf2-recon: issues/netcode-dll/05-split.md, step 9.

namespace LazyWorks::SF2Patch::hooks {

using SessionProvider = bool (*)();

/// <summary>A network session is live, as the current provider says. Any thread.</summary>
bool session_live();

/// <summary>Replaces the provider (tests, and later the netdll lookup); returns the previous one. Any thread.</summary>
SessionProvider set_session_provider(SessionProvider provider);

/// <summary>The provider in force until replaced: today net_session_active(). Defined in session_default.cpp (winmm only).</summary>
bool default_session_provider();

}  // namespace LazyWorks::SF2Patch::hooks
