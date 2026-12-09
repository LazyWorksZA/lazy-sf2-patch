#pragma once
// The host's difficulty for a co-op flight with no game calls (unit tested): the wire block, its validation, the labels
// and the swap bookkeeping. The game glue reads and writes the Options tree; this decides.
#include <cstdint>
#include <string>

namespace LazyWorks::SF2Patch::hooks::hostdiff {

inline constexpr const wchar_t* kSection = L"GameplayOptions";
/// <summary>The ten difficulty keys, in the order they travel and are logged.</summary>
inline constexpr const wchar_t* kKeys[10] = {L"FlightModel", L"WeaponEffectiveness", L"Avionics", L"Targeting", L"HUDDisplay",
                                             L"Landing",     L"Collision",           L"Blackout", L"AmmoUsage",  L"FuelUsage"};

/// <summary>Simulation (0 Easy, 1 Normal, 2 Hard, 3 Custom; the label only) and the ten values (each 0..2).</summary>
struct Block {
    uint8_t simulation = 0;
    uint8_t v[10] = {};
};

/// <summary>Whether every value is in range; on false bad_index is -1 for Simulation or 0..9 for a key (else untouched).</summary>
inline bool valid(const Block& b, int* bad_index) {
    if (b.simulation > 3) {
        if (bad_index) *bad_index = -1;
        return false;
    }
    for (int i = 0; i < 10; ++i)
        if (b.v[i] > 2) {
            if (bad_index) *bad_index = i;
            return false;
        }
    return true;
}

/// <summary>Easy, Normal, Hard or Custom; nullptr when out of range.</summary>
inline const wchar_t* preset_name(uint8_t simulation) {
    static const wchar_t* const kNames[4] = {L"Easy", L"Normal", L"Hard", L"Custom"};
    return simulation < 4 ? kNames[simulation] : nullptr;
}

/// <summary>The lobby line a pilot reads about the host's difficulty.</summary>
inline std::wstring pilot_line(bool host_on, uint8_t simulation) {
    const wchar_t* name = preset_name(simulation);
    if (!host_on || !name) return L"Difficulty: each pilot's own";
    return std::wstring(L"Difficulty: host's (") + name + L")";
}

/// <summary>Keeps the pilot's own values while the host's are in the tree.</summary>
class Swap {
public:
    /// <summary>Stores own; true only when no swap was active (a second apply keeps the first own values).</summary>
    bool apply(const Block& own, const Block& host) {
        (void)host;
        if (active_) return false;
        own_ = own;
        active_ = true;
        return true;
    }
    /// <summary>True once per apply, with the stored own values.</summary>
    bool restore(Block* own_out) {
        if (!active_) return false;
        active_ = false;
        if (own_out) *own_out = own_;
        return true;
    }
    bool active() const { return active_; }

private:
    Block own_;
    bool active_ = false;
};

}  // namespace LazyWorks::SF2Patch::hooks::hostdiff
