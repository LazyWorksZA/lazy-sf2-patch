#pragma once
// Records of live aircraft and weapons, shared by the winmm tracker (hooks) and the Tacview exporter DLL (walks).
// Free of Windows headers.
#include <cstdint>

namespace LazyWorks::SF2Patch::acmi {

/// <summary>
/// An aircraft's side, from the object's side flag bits (FRIENDLY, ENEMY, NEUTRAL): the object manager hands out
/// one flag bit for each, and they live in the object's flag word.
/// </summary>
enum class AircraftSide : uint8_t {
    Unknown = 0,  // none of the three bits is set, or the masks are not known yet
    Friendly,
    Enemy,
    Neutral,
};

/// <summary>The recorder's classes of weapon (the values are TacviewRec::kMissile, kBomb and kRocket).</summary>
enum class WeaponClass : uint8_t { Missile = 1, Bomb = 2, Rocket = 3 };

/// <summary>One live aircraft object. Pointers are valid only as long as the producer says (a callback, or until the next walk).</summary>
struct LiveAircraft {
    void* obj;
    const wchar_t* name;     // the object's name string, at most 63 characters
    unsigned long long seq;  // unique, increasing, never reused (an address can be)
    bool is_player;          // the player's aircraft; at most one entry, none once the player is destroyed. The only
                             // "which is the player" test to use.
    AircraftSide side;       // FRIENDLY/ENEMY/NEUTRAL flag bit read when sampled; Unknown if the masks are not known
    unsigned long long created_ms;  // GetTickCount64() at construction: diagnostics only, never identity (0 from a walk)
    const char* type_name;   // aircraft type as ASCII (e.g. "F-100D"), at most 31 characters; empty when unknown
    bool inactive = false;   // finished (destroyed): reported once by a walk, after it was live in an earlier sample
};

/// <summary>One live weapon (missile, bomb or rocket in flight).</summary>
struct LiveWeapon {
    void* obj;
    const char* name;                // weapon type name as ASCII, at most 63 characters (may be empty)
    unsigned long long seq;          // unique, increasing, never reused
    unsigned char weapon_class;      // WeaponClass
    unsigned long long parent_seq;   // the shooting aircraft's seq (LiveAircraft::seq), or 0 if unknown
    AircraftSide side;               // Unknown if neither flag bit is set or masks are unknown
    bool inactive = false;           // finished (detonated or burnt out): reported once, after it was live in an earlier sample
};

}  // namespace LazyWorks::SF2Patch::acmi
