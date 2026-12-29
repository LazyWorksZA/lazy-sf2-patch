#pragma once
// Orders the replayed launches of one avatar (weapon_net.cpp): the game holds only one remote fire request per
// aircraft, consumed on its next frame. No game or Windows types, so the rules can be tested without the game.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "net/launch_decision.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {

inline constexpr size_t kLaunchQueueCap = 64;  // all avatars together
inline constexpr double kLaunchWaitSeconds = 0.5;  // game time; a station that never fires keeps the request set

/// <summary>A WeaponLaunch as it came off the wire. The avatar is only the queue key. decision: the
/// host's, made when the launch arrived.</summary>
struct QueuedLaunch {
    const void* avatar;
    double queued;
    size_t len;
    uint8_t data[sizeof(net::WeaponLaunchMsg)];
    net::LaunchDecision decision;
};

class LaunchQueue {
public:
    enum class Offer { ApplyNow, Queued, Full };

    Offer offer(const void* avatar, bool fire_set, const uint8_t* data, size_t len, double now,
                const net::LaunchDecision& decision = {}) {
        if (!pending(avatar) && !waiting(avatar, fire_set, now)) return Offer::ApplyNow;
        if (n_ == kLaunchQueueCap || len > sizeof(QueuedLaunch::data)) return Offer::Full;
        QueuedLaunch& q = e_[n_++];
        q.avatar = avatar;
        q.queued = now;
        q.len = len;
        std::memcpy(q.data, data, len);
        q.decision = decision;
        return Offer::Queued;
    }

    bool pending(const void* avatar) const {
        for (size_t i = 0; i < n_; ++i)
            if (e_[i].avatar == avatar) return true;
        return false;
    }

    /// <summary>The avatar was just given a fire order.</summary>
    void ordered(const void* avatar, double now) {
        Order* slot = &orders_[0];
        for (Order& o : orders_) {
            if (o.avatar == avatar) {
                slot = &o;
                break;
            }
            if (slot->avatar && (!o.avatar || o.at < slot->at)) slot = &o;
        }
        *slot = Order{avatar, now};
    }

    /// <summary>The fire request is set and its order is still fresh; a request never consumed stops counting.</summary>
    bool waiting(const void* avatar, bool fire_set, double now) const {
        if (!fire_set) return false;
        for (const Order& o : orders_)
            if (o.avatar == avatar) return now >= o.at && now - o.at <= kLaunchWaitSeconds;
        return false;
    }

    /// <summary>Station counts are about to change: launches queued, or a fire order still waiting.</summary>
    bool busy(const void* avatar, bool fire_set, double now) const {
        return pending(avatar) || waiting(avatar, fire_set, now);
    }

    /// <summary>Releases at most the oldest entry of each avatar: not waiting(), or queued too long.</summary>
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
            if (done || (!expired && waiting(avatar, fire_set(avatar), now))) {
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
        for (Order& o : orders_)
            if (o.avatar == avatar) o = Order{};
    }

    void clear() {
        n_ = 0;
        for (Order& o : orders_) o = Order{};
    }

private:
    struct Order {
        const void* avatar = nullptr;
        double at = 0;
    };

    void erase(size_t i) {
        std::memmove(&e_[i], &e_[i + 1], (n_ - i - 1) * sizeof(QueuedLaunch));
        --n_;
    }

    QueuedLaunch e_[kLaunchQueueCap];
    size_t n_ = 0;
    Order orders_[net::kMaxPilots];
};

}  // namespace LazyWorks::SF2Patch::hooks
