#pragma once

namespace LazyWorks::SF2Patch::netdll {

enum class Event { InitDLL, ExitDLL, Unload };

/// <summary>The lazysf2.log line for a lifecycle event of the netcode DLL.</summary>
constexpr const char* event_line(Event e) {
    switch (e) {
        case Event::InitDLL: return "netdll: InitDLL";
        case Event::ExitDLL: return "netdll: ExitDLL";
        case Event::Unload: return "netdll: DLL_PROCESS_DETACH (unload)";
    }
    return "";
}

}  // namespace LazyWorks::SF2Patch::netdll
