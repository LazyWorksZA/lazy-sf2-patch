#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace LazyWorks::SF2Patch::acmi {

/// Identifies a walked object: the ObjectManager group index, the slot in it, and the object pointer in that slot.
struct SlotKey {
    uint8_t group;
    uint32_t slot;
    const void* obj;
};

/// Gives objects found by walking the game's slots Tacview ids that stay stable while the same object stays in its slot.
/// Ids start at 1 and are never reused within a flight. Allocates, so call it outside the walk loops.
class ObjectIds {
public:
    /// Starts a new flight: forgets every object and restarts the ids at 1.
    void reset() {
        entries_.clear();
        replaced_.clear();
        next_ = 1;
        sample_ = 1;
    }

    /// Returns the id of the object in this slot, allocating one when the slot is new or holds another object.
    uint64_t id_for(const SlotKey& k) {
        Entry& e = entries_[pack(k)];
        if (e.id != 0 && e.obj == k.obj) {
            e.seen = sample_;
            return e.id;
        }
        if (e.id != 0) replaced_.push_back(e.id);
        e.id = next_++;
        e.obj = k.obj;
        e.seen = sample_;
        return e.id;
    }

    /// The id of the object in this slot, or 0 when it has none (unknown slot, or another object in it). Never allocates.
    uint64_t find(const SlotKey& k) const {
        const auto it = entries_.find(pack(k));
        return it != entries_.end() && it->second.obj == k.obj ? it->second.id : 0;
    }

    /// Calls gone(id) once for each id not seen since the last end_sample, then starts the next sample.
    template <class F>
    void end_sample(F&& gone) {
        for (uint64_t id : replaced_) gone(id);
        replaced_.clear();
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->second.seen != sample_) {
                gone(it->second.id);
                it = entries_.erase(it);
            } else {
                ++it;
            }
        }
        ++sample_;
    }

private:
    struct Entry {
        uint64_t id = 0;
        const void* obj = nullptr;
        uint64_t seen = 0;
    };
    static uint64_t pack(const SlotKey& k) { return (uint64_t(k.group) << 32) | k.slot; }

    std::unordered_map<uint64_t, Entry> entries_;
    std::vector<uint64_t> replaced_;
    uint64_t next_ = 1;
    uint64_t sample_ = 1;
};

}  // namespace LazyWorks::SF2Patch::acmi
