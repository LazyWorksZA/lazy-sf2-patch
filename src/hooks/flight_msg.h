#pragma once
// A line of text in the flight's own message window (the MSG service). See lazy-sf2-recon: recon-notes §43.2.

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Shows text in the flight's message window, amber. Game thread only (the service has no locks). Does nothing
/// outside a flight or on an unexpected FlightEngine build; a failure is logged once.</summary>
void flight_message(const wchar_t* text);

}  // namespace LazyWorks::SF2Patch::hooks
