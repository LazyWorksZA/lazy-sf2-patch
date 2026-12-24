#pragma once
// Orders the replayed launches of one avatar (weapon_net.cpp): the game holds only one remote fire request per
// aircraft, consumed on its next frame. No game or Windows types, so the rules can be tested without the game.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

inline constexpr size_t kLaunchQueueCap = 64;  // all avatars together
inline constexpr double kLaunchWaitSeconds = 0.5;  // game time; a station that never fires keeps the request set

/// <summary>A WeaponLaunch as it came off the wire. The avatar is only the queue key.</summary>
struct QueuedLaunch {
    const void* avatar;
    double queued;
    size_t len;
    uint8_t data[sizeof(net::WeaponLaunchMsg)];
};

class LaunchQueue {
public:
    enum class Offer { ApplyNow, Queued, Full };

    Offer offer(const void* avatar, bool fire_set, const uint8_t* data, size_t len, double now) {
        if (!fire_set && !pending(avatar)) return Offer::ApplyNow;
        if (n_ == kLaunchQueueCap || len > sizeof(QueuedLaunch::data)) return Offer::Full;
        QueuedLaunch& q = e_[n_++];
        q.avatar = avatar;
        q.queued = now;
        q.len = len;
        std::memcpy(q.data, data, len);
        return Offer::Queued;
    }

    bool pending(const void* avatar) const {
        for (size_t i = 0; i < n_; ++i)
            if (e_[i].avatar == avatar) return true;
        return false;
    }

    /// <summary>Releases at most the oldest entry of each avatar: fire_set(avatar) clear, or waited too long.</summary>
    template <class FireSet, class Apply>
    void tick(double now, FireSet&& fire_set, Apply&& apply) {
        const void* seen[kLaunchQueueCap];
        size_t nseen = 0;
        for (size_t i = 0; i < n_;) {
            const void* const avatar = e_[i].avatar;
            bool done = false;
            for (size_t k = 0; k < nseen && !done; ++k) done = seen[k] == avatar;
            if (!done) seen[nseen++] = avatar;
            const bool expired = now < e_[i].queued || now - e_[i].queued > kLaunchWaitSeconds;
            if (done || (!expired && fire_set(avatar))) {
                ++i;
                continue;
            }
            const QueuedLaunch q = e_[i];
            erase(i);
            apply(q);
        }
    }

    void forget(const void* avatar) {
        for (size_t i = 0; i < n_;)
            if (e_[i].avatar == avatar) erase(i);
            else ++i;
    }

    void clear() { n_ = 0; }

private:
    void erase(size_t i) {
        std::memmove(&e_[i], &e_[i + 1], (n_ - i - 1) * sizeof(QueuedLaunch));
        --n_;
    }

    QueuedLaunch e_[kLaunchQueueCap];
    size_t n_ = 0;
};

}  // namespace LazyWorks::SF2Patch::hooks
