#pragma once
// The flak bursts of the AI: which of the host's go to the joined PCs, and when a joined PC plays them.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <vector>

#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::net {

/// <summary>An explosion of a gun with an effect or a sound. The impacts of high explosive rounds have neither.</summary>
inline bool is_flak_burst(uint32_t weapon, int32_t effect, int32_t sound) {
    return weapon_is_gun(weapon) && (effect != -1 || sound != -1);
}

struct FlakLimits {
    double range = 20000.0;  // m, from the nearest pilot to the burst
    size_t per_second = 40;
    double period = 0.1;  // game seconds between sends
};

struct FlakCounts {
    size_t peak = 0;  // most bursts within range that came in during 1 s
    uint64_t over_limit = 0, out_of_range = 0;
};

/// <summary>The host's side. A burst that does not fit under the limit waits, and competes with the others by distance
/// at every step, until it bursts.</summary>
class FlakWatch {
public:
    FlakWatch() = default;
    explicit FlakWatch(const FlakLimits& limits) : limits_(limits) {}

    void add(double now, uint32_t gun, const double pos[3], double delay) {
        clock(now);
        Waiting w{};
        if (!quantise_flak(gun, pos, delay, &w.rec)) return;
        w.came = now;
        w.due = now + std::max(0.0, delay);
        std::copy(pos, pos + 3, w.pos);
        waiting_.push_back(w);
    }

    /// <summary>send(const FlakBurstRec*, size_t n), at most once a period.</summary>
    template <class Send>
    void step(double now, const double (*pilots)[3], size_t n_pilots, Send send) {
        clock(now);
        if (now - last_ < limits_.period - kSlack) return;
        last_ = now;
        size_t kept = 0;
        for (Waiting& w : waiting_) {
            w.d2 = std::numeric_limits<double>::infinity();
            for (size_t p = 0; p < n_pilots; ++p) {
                double d2 = 0;
                for (int i = 0; i < 3; ++i) d2 += (w.pos[i] - pilots[p][i]) * (w.pos[i] - pilots[p][i]);
                w.d2 = std::min(w.d2, d2);
            }
            if (!(w.d2 <= limits_.range * limits_.range)) {
                ++counts_.out_of_range;
                continue;
            }
            if (!w.judged) {
                w.judged = true;
                came_.push_back(w.came);
                while (came_.front() <= w.came - 1.0 + kSlack) came_.pop_front();
                counts_.peak = std::max(counts_.peak, came_.size());
            } else if (w.due < now - kSlack) {
                ++counts_.over_limit;
                continue;
            }
            waiting_[kept++] = w;
        }
        waiting_.resize(kept);

        while (!sent_.empty() && sent_.front() <= now - 1.0 + kSlack) sent_.pop_front();
        const size_t room = limits_.per_second > sent_.size() ? limits_.per_second - sent_.size() : 0;
        const size_t n = std::min({room, waiting_.size(), kFlakBurstsMax});
        const auto nearer = [](const Waiting& a, const Waiting& b) { return a.d2 != b.d2 ? a.d2 < b.d2 : a.due < b.due; };
        std::partial_sort(waiting_.begin(), waiting_.begin() + n, waiting_.end(), nearer);
        if (n) {
            FlakBurstRec recs[kFlakBurstsMax];
            for (size_t i = 0; i < n; ++i) {
                recs[i] = waiting_[i].rec;
                FlakBurstRec left{};
                quantise_flak(recs[i].gun, waiting_[i].pos, waiting_[i].due - now, &left);
                recs[i].delay_ms = left.delay_ms;
                sent_.push_back(now);
            }
            waiting_.erase(waiting_.begin(), waiting_.begin() + n);
            send(static_cast<const FlakBurstRec*>(recs), n);
        }
        counts_.over_limit += std::erase_if(waiting_, [now](const Waiting& w) { return w.due <= now + kSlack; });
    }

    const FlakCounts& counts() const { return counts_; }
    /// <summary>Drops the waiting bursts, keeps the counts.</summary>
    void forget() {
        waiting_.clear();
        came_.clear();
        sent_.clear();
        last_ = seen_ = kNever;
    }
    void reset() {
        forget();
        counts_ = {};
    }

private:
    static constexpr double kSlack = 1e-6;
    static constexpr double kNever = -std::numeric_limits<double>::infinity();

    struct Waiting {
        FlakBurstRec rec;
        double came, due, pos[3], d2;
        bool judged;  // it had its first step
    };

    // A clock that goes back is another mission's: its times mean nothing here.
    void clock(double now) {
        if (now < seen_ - kSlack) forget();
        seen_ = now;
    }

    FlakLimits limits_;
    FlakCounts counts_;
    std::vector<Waiting> waiting_;
    std::deque<double> came_, sent_;  // times of the last second
    double last_ = kNever, seen_ = kNever;
};

/// <summary>A joined PC's side: the received bursts until they are due on its own clock.</summary>
class FlakQueue {
public:
    void add(const FlakBurstsHead& head, const FlakBurstRec* recs, double host_now, double local_now) {
        const double age = std::max(0.0, host_now - frame_time(head.host_ms, host_now));
        for (size_t i = 0; i < head.count; ++i) {
            const FlakBurstRec& r = recs[i];
            const double left = r.delay_ms / 1000.0 - age;
            if (left < -kLatest) {
                ++too_late_;
                continue;
            }
            waiting_.push_back({local_now + std::max(0.0, left), r.gun,
                                {r.pos[0] / 100.0, r.pos[1] / 100.0, r.pos[2] / 100.0}});
        }
    }
    /// <summary>play(uint16_t gun, const double* pos) for every burst that is due, once.</summary>
    template <class Play>
    void take(double local_now, Play play) {
        size_t kept = 0;
        for (const Due& d : waiting_) {
            if (d.at > local_now + kFarthest) continue;  // the clock went back: a new mission
            if (d.at > local_now)
                waiting_[kept++] = d;
            else
                play(d.gun, static_cast<const double*>(d.pos));
        }
        waiting_.resize(kept);
    }
    /// <summary>Bursts that came over kLatest late, for example after this PC's game stood still.</summary>
    uint64_t too_late() const { return too_late_; }
    void clear() { waiting_.clear(); }
    void reset() {
        clear();
        too_late_ = 0;
    }

private:
    static constexpr double kLatest = 2.0;     // s
    static constexpr double kFarthest = 66.0;  // s: more than the longest delay of a message
    struct Due {
        double at;
        uint16_t gun;
        double pos[3];
    };
    std::vector<Due> waiting_;
    uint64_t too_late_ = 0;
};

}  // namespace LazyWorks::SF2Patch::net
