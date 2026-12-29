#pragma once
// Which of the AI's weapon releases the host sends to the joined pilots, and who does not get a launch (a player's too).
#include <cmath>
#include <cstdint>

namespace LazyWorks::SF2Patch::net {

inline constexpr double kAiUnguidedRange = 40000.0;  // m, joined pilot's jet to the release
inline constexpr int kAiUnguidedPerSecond = 30;
inline constexpr int kCruiseDataType = 7;  // WeaponDataType of a cruise missile

enum class AiLaunch : uint8_t { Send, NoKey, Cruise, TooFar, TooMany };
struct AiLaunchIn {
    bool guided;
    int data_type;
    bool has_key;
    double nearest_pilot;  // m
};
/// <summary>peak_per_second: the most calls in one whole game second, whatever their verdict.</summary>
struct AiLaunchCounts {
    uint32_t total, sent, no_key, cruise, too_far, too_many, peak_per_second, not_queued;
};

/// <summary>Whether the host's AI missile still does damage here: not once the joined pilot it is aimed at has been sent
/// its launch, as that PC flies the live one.</summary>
inline bool ai_launch_stays_live(bool guided, bool target_is_client_jet, bool sent) {
    return !(guided && target_is_client_jet && sent);
}

/// <summary>Whether a client gets a launch, the AI's or a player's: not a pilot who is away (paused) and whose own jet it is aimed at. The host's
/// missile stays live then, and that PC would fly a second one when the pilot is back.</summary>
inline bool launch_goes_to(bool guided, bool at_its_jet, bool away) {
    return !(guided && at_its_jet && away);
}

class AiLaunchGate {
public:
    /// <param name="now">Game seconds.</param>
    AiLaunch check(const AiLaunchIn& in, double now) {
        ++counts_.total;
        if (const double second = std::floor(now); second != second_) second_ = second, in_second_ = 0;
        if (++in_second_ > counts_.peak_per_second) counts_.peak_per_second = in_second_;
        if (!in.has_key) return ++counts_.no_key, AiLaunch::NoKey;
        if (in.data_type == kCruiseDataType) return ++counts_.cruise, AiLaunch::Cruise;
        if (!in.guided) {
            if (in.nearest_pilot > kAiUnguidedRange) return ++counts_.too_far, AiLaunch::TooFar;
            // The ring holds the times of the last sent unguided launches; next_ is the oldest once it is full.
            if (held_ && now < times_[(next_ + kAiUnguidedPerSecond - 1) % kAiUnguidedPerSecond]) next_ = held_ = 0;
            if (held_ == kAiUnguidedPerSecond && now - times_[next_] < 1.0) return ++counts_.too_many, AiLaunch::TooMany;
            times_[next_] = now;
            next_ = (next_ + 1) % kAiUnguidedPerSecond;
            if (held_ < kAiUnguidedPerSecond) ++held_;
        }
        ++counts_.sent;
        return AiLaunch::Send;
    }
    /// <summary>A launch check() let through could not be queued after all.</summary>
    void not_queued() { --counts_.sent, ++counts_.not_queued; }
    const AiLaunchCounts& counts() const { return counts_; }
    void reset() { *this = AiLaunchGate{}; }

private:
    AiLaunchCounts counts_{};
    double second_ = 0;
    uint32_t in_second_ = 0;
    double times_[kAiUnguidedPerSecond] = {};
    int next_ = 0, held_ = 0;
};

}  // namespace LazyWorks::SF2Patch::net
