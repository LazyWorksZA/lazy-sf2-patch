#pragma once
// Which of the pilot's own guided missiles an explosion was: the game's damage call has only the weapon and the place.
// Free of game state so the tests can run it.
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>A client's own guided missiles, from launch to explosion.</summary>
class OwnBlasts {
public:
    static constexpr int kLaunches = 32;
    /// <summary>decides: launch_pilot_decides. A shot beyond kLaunches replaces the oldest.</summary>
    void launched(const void* missile, uint32_t id, uint16_t seq, bool decides) {
        s_[next_++ % kLaunches] = Shot{missile, id, seq, decides};
    }
    /// <summary>The game reuses a missile's address, so the object id must match too.</summary>
    void exploded(const void* missile, uint32_t id, uint32_t weapon, const double pos[3]) {
        for (Shot& s : s_) {
            if (s.missile != missile || s.id != id) continue;
            s.exploded = true;
            s.weapon = weapon;
            for (int i = 0; i < 3; ++i) s.pos[i] = pos[i];
        }
    }
    /// <summary>The launch whose explosion was at exactly pos. 0: none, or another PC decides.</summary>
    uint16_t launch_of(uint32_t weapon, const double pos[3]) const {
        for (const Shot& s : s_)
            if (s.exploded && s.weapon == weapon && s.pos[0] == pos[0] && s.pos[1] == pos[1] && s.pos[2] == pos[2])
                return s.decides ? s.seq : uint16_t{0};
        return 0;
    }
    void reset() { *this = OwnBlasts{}; }

private:
    struct Shot {
        const void* missile = nullptr;
        uint32_t id = 0;
        uint16_t seq = 0;
        bool decides = false, exploded = false;
        uint32_t weapon = 0;
        double pos[3]{};
    };
    Shot s_[kLaunches];
    unsigned next_ = 0;
};

}  // namespace LazyWorks::SF2Patch::hooks
