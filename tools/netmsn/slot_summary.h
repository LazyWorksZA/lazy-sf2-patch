// Throwaway spike (not shipped): formatting of the per-slot call counts of the wrapper mission DLL's summary line.
#pragma once

#include <cstdio>
#include <string>

namespace netmsn {

/// <summary>"summary (why), calls per slot: 0:3 5:1", listing only the slots that were called, or "none".</summary>
inline std::string format_slot_summary(const char* why, const long* counts, int n) {
    std::string out = std::string("summary (") + why + "), calls per slot:";
    bool any = false;
    for (int i = 0; i < n; ++i) {
        if (!counts[i]) continue;
        char item[32];
        std::snprintf(item, sizeof item, " %d:%ld", i, counts[i]);
        out += item;
        any = true;
    }
    if (!any) out += " none";
    return out;
}

/// <summary>"net events (why), count per type: 6:3 11:1" for the NET object-event counts, or "none".</summary>
inline std::string format_type_summary(const char* why, const long* counts, int n) {
    std::string out = std::string("net events (") + why + "), count per type:";
    bool any = false;
    for (int i = 0; i < n; ++i) {
        if (!counts[i]) continue;
        char item[32];
        std::snprintf(item, sizeof item, " %d:%ld", i, counts[i]);
        out += item;
        any = true;
    }
    if (!any) out += " none";
    return out;
}

}  // namespace netmsn
