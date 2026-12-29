#pragma once
// The host's side of a state list: each record goes out when it differs from the last one sent.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "net/hit_logic.h"

namespace LazyWorks::SF2Patch::net {

inline uint64_t key_id(const ObjKey& k) {
    return static_cast<uint64_t>(k.kind) << 32 | static_cast<uint64_t>(k.a) << 16 | k.b;
}

/// <summary>Traits T: Rec (packed wire record), kMax (records per message), kFullList (flag), static uint64_t id(const
/// Rec&), static bool on(const Rec&), static Rec off(const Rec&). send(const Rec*, size_t n, uint8_t flags) is false when
/// nothing went out.</summary>
template <class T>
class StateSender {
public:
    using Rec = typename T::Rec;

    void begin() {
        changed_.clear();
        ++pass_;
    }
    /// <summary>For each thing visited since begin().</summary>
    void state(const Rec& r) {
        const auto it = sent_.find(T::id(r));
        if (it != sent_.end()) it->second.seen = pass_;
        if (it == sent_.end() ? T::on(r) : !same(it->second.rec, r)) changed_.push_back(r);
    }
    /// <summary>Sends what differs, and as off each one last sent that was not visited.</summary>
    template <class Send>
    void finish(Send send) {
        for (const auto& [id, sent] : sent_)
            if (sent.seen != pass_) changed_.push_back(T::off(sent.rec));
        for (size_t at = 0; at < changed_.size(); at += T::kMax) {
            const size_t n = std::min(T::kMax, changed_.size() - at);
            if (!send(changed_.data() + at, n, uint8_t{0})) break;
            for (size_t i = 0; i < n; ++i) note(changed_[at + i]);
        }
    }
    /// <summary>One record at once, if it changed.</summary>
    template <class Send>
    void now(const Rec& r, Send send) {
        const auto it = sent_.find(T::id(r));
        if (it == sent_.end() ? !T::on(r) : same(it->second.rec, r)) return;
        if (send(&r, size_t{1}, uint8_t{0})) note(r);
    }
    /// <summary>Every record that is on; one empty part when there is none.</summary>
    template <class Send>
    void full_list(Send send) const {
        Rec part[T::kMax];
        size_t n = 0;
        uint8_t flags = T::kFullList;
        for (const auto& [id, sent] : sent_) {
            if (n == T::kMax) {
                if (!send(part, n, flags)) return;
                n = 0;
                flags = 0;
            }
            part[n++] = sent.rec;
        }
        send(part, n, flags);
    }
    void clear() {
        sent_.clear();
        changed_.clear();
    }

private:
    static bool same(const Rec& a, const Rec& b) { return std::memcmp(&a, &b, sizeof(Rec)) == 0; }
    /// Only records that are on are held: any other one is as if it was sent as off.
    void note(const Rec& r) {
        if (T::on(r))
            sent_[T::id(r)] = {r, pass_};
        else
            sent_.erase(T::id(r));
    }
    struct Sent {
        Rec rec;
        uint32_t seen;  // the last pass that visited it
    };
    std::unordered_map<uint64_t, Sent> sent_;
    std::vector<Rec> changed_;
    uint32_t pass_ = 0;
};

}  // namespace LazyWorks::SF2Patch::net
