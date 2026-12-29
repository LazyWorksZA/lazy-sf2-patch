#pragma once
// Who flies the real missile of a launch, and which client does not get the launch: the host's one decision for a
// player's launch, and the rule it shares with the AI's.
#include <cstdint>
#include <optional>

#include "net/missile_path.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

/// <summary>Whether a client gets a guided launch, the AI's or a player's: not a pilot who is away (paused) and whose own
/// jet it is aimed at. The host's missile stays live then, and that PC would fly a second one when the pilot is
/// back.</summary>
inline bool launch_goes_to(bool guided, bool at_its_jet, bool away) { return !(guided && at_its_jet && away); }

/// <summary>Client slots, -1 none: the one whose avatar the target is, and the one whose own jet it is. A parked client
/// has no avatar, but the jet is still theirs.</summary>
struct LaunchTarget {
    int avatar = -1, jet_of = -1;
};

/// <summary>Made once, when the launch arrives or is released: the target may park or return while it waits.</summary>
struct LaunchDecision {
    bool guided = false;     // by the host's own data
    int target_client = -1;  // the slot whose avatar was the target
    uint16_t flyer = 0;      // the peer that flies the real missile, if it is guided
    int held_back = -1;      // the slot that does not get the launch
    bool goes_to(int slot) const { return slot != held_back; }
};

/// <param name="guidance_type">The host's own data for the weapon; none: it does not know the weapon.</param>
inline LaunchDecision decide_launch(const WeaponLaunchMsg& m, std::optional<int> guidance_type, const LaunchTarget& t) {
    LaunchDecision d;
    d.guided = guidance_type.value_or(0) != 0;
    d.target_client = t.avatar;
    d.flyer = launch_flyer(m, guidance_type.value_or(0), t.avatar);
    if (!launch_goes_to(d.guided, t.jet_of >= 0, t.jet_of != t.avatar)) d.held_back = t.jet_of;
    return d;
}

/// <summary>The role of a client's launch on the host, by its decision and not by where the target's pilot is now.</summary>
inline LaunchRole host_launch_role(const LaunchDecision& d, bool target_is_ours, bool target_here, bool searches) {
    return launch_role(d.guided, target_is_ours, true, target_here && d.target_client < 0, searches);
}

/// <summary>Whether the host's own launch went out. A client it was held back from is not counted: with no one else to
/// send to, nothing failed.</summary>
inline bool launch_went_out(int sent, int failed) { return sent > 0 || failed == 0; }

}  // namespace LazyWorks::SF2Patch::net
