#pragma once
// The host's difficulty for a co-op flight with no game calls (unit tested): the wire block, its validation, the labels
// and the swap bookkeeping. The game glue reads and writes the Options tree; this decides.
#include <cstdint>
#include <cwchar>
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

inline constexpr const wchar_t* kHostFlagSection = L"OtherOptions";
inline constexpr const wchar_t* kHostFlagKey = L"LobbyHostDifficulty";

/// <summary>The host's toggle from its Options.ini text: "0" = each pilot's own, "1" = the host's. Anything else (missing or
/// invalid) is On; valid is false then.</summary>
inline bool parse_host_flag(const wchar_t* text, bool* valid) {
    const bool ok = text && (text[0] == L'0' || text[0] == L'1') && text[1] == L'\0';
    if (valid) *valid = ok;
    return ok ? text[0] == L'1' : true;
}

/// <summary>The toggle's text: the label, with the blue tick (or brackets, without the font's glyphs) when On.</summary>
inline std::wstring toggle_text(bool on, bool font_has_glyphs) {
    const std::wstring label = L"Pilots use my difficulty";
    if (!on) return label;
    return font_has_glyphs ? label + L" \u2713" : L"[" + label + L"]";
}

/// <summary>MenuSystem is opening the screen `name` (its screen open, the one way into any screen): while a swap is active the pilot's own
/// values must be back before any page of Options reads or saves them. Other screens leave the borrowed values alone (the flight loads them).</summary>
inline bool options_open_restores(const wchar_t* name, bool swap_active) {
    return swap_active && name && _wcsicmp(name, L"OptionsScreen") == 0;
}

/// <summary>What the Options.ini save detour does around a save.</summary>
struct SaveAction {
    bool restore_own = false;    // the host's borrowed values are in the tree: the pilot's own go in first
    bool refresh_host = false;   // a hosting lobby, on the menu thread: the saved difficulty values go to the pilots
};
inline SaveAction save_action(bool swap_active, bool hosting_lobby, bool on_menu_thread) { return {swap_active, hosting_lobby && on_menu_thread}; }

/// <summary>The [GameplayOptions] numbers of an Options.ini tree. Never read or write these keys as text, not even once.
/// See lazy-sf2-recon: recon-notes §47.6.</summary>
class Values {
public:
    virtual int get(const wchar_t* key, int def) = 0;
    virtual void set(const wchar_t* key, int value) = 0;

protected:
    ~Values() = default;
};

/// <summary>The host's Simulation and ten values for the roster: an unknown Simulation counts as Custom, any other odd or missing value as 0.</summary>
inline Block read_host(Values& ini) {
    Block b;
    const int sim = ini.get(L"Simulation", 3);
    b.simulation = static_cast<uint8_t>(sim < 0 || sim > 3 ? 3 : sim);
    for (int i = 0; i < 10; ++i) {
        const int v = ini.get(kKeys[i], 0);
        b.v[i] = static_cast<uint8_t>(v < 0 || v > 2 ? 0 : v);
    }
    return b;
}

/// <summary>How a swap went.</summary>
struct Swapped {
    unsigned failed = 0;    // bit i: the host's value for kKeys[i] did not take
    bool own_back = false;  // after a failure: the pilot's own values are all back
    int in_tree[10] = {};   // the ten values read back after the host's were written
    bool ok() const { return failed == 0; }
};

/// <summary>Keeps the pilot's own values while the host's are in the tree. Every write is checked by reading it back.</summary>
class Swap {
public:
    /// <summary>Stores the pilot's own values (a missing key reads as 0); no-op while a swap is active, so the first ones stay.</summary>
    void keep_own(Values& ini) {
        if (active_) return;
        for (int i = 0; i < 10; ++i) own_[i] = ini.get(kKeys[i], 0);
        active_ = true;
    }
    /// <summary>Writes the host's values, after keep_own. If one does not take, the pilot's own go back; the swap stays active only if that fails too.</summary>
    Swapped write_host(Values& ini, const Block& host) {
        Swapped r;
        for (int i = 0; i < 10; ++i) {
            r.in_tree[i] = put(ini, i, host.v[i]);
            if (r.in_tree[i] != host.v[i]) r.failed |= 1u << i;
        }
        if (!r.ok()) r.own_back = restore(ini);
        return r;
    }
    /// <summary>Writes the pilot's own values and leaves the swap active; true when every value took.</summary>
    bool write_own(Values& ini) const {
        bool all = true;
        for (int i = 0; i < 10; ++i) all = put(ini, i, own_[i]) == own_[i] && all;
        return all;
    }
    /// <summary>Puts the pilot's own values back and ends the swap; false (still active) when one did not take. True when no swap is active.</summary>
    bool restore(Values& ini) {
        if (active_ && write_own(ini)) active_ = false;
        return !active_;
    }
    bool active() const { return active_; }

private:
    /// <summary>Writes kKeys[i] and returns what the tree holds afterwards.</summary>
    static int put(Values& ini, int i, int value) {
        ini.set(kKeys[i], value);
        return ini.get(kKeys[i], 0);
    }

    int own_[10] = {};
    bool active_ = false;
};

}  // namespace LazyWorks::SF2Patch::hooks::hostdiff
