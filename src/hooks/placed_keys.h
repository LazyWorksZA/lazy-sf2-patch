#pragma once
// The keys of the live objects at bases (AAA, SAM, radar, parked aircraft): object id to (area index, structure
// index). No game or Windows dependencies.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>Filled once when a mission starts, sealed, then only read.</summary>
class PlacedKeys {
public:
    void clear() { keys_.clear(); }
    void add(uint32_t id, uint16_t area, uint16_t index) { keys_.push_back({id, area, index}); }
    void seal() {
        std::sort(keys_.begin(), keys_.end(), [](const Key& a, const Key& b) { return a.id < b.id; });
    }
    bool find(uint32_t id, uint16_t* area, uint16_t* index) const {
        const auto it = std::lower_bound(keys_.begin(), keys_.end(), id,
                                         [](const Key& k, uint32_t v) { return k.id < v; });
        if (it == keys_.end() || it->id != id) return false;
        *area = it->area;
        *index = it->index;
        return true;
    }
    size_t size() const { return keys_.size(); }

private:
    struct Key {
        uint32_t id;
        uint16_t area, index;
    };
    std::vector<Key> keys_;
};

}  // namespace LazyWorks::SF2Patch::hooks
