#pragma once
// Pure parts of the keyed spawn draws (world_sync.cpp): where each spawn decision of the mission's creation pass reads
// the shared RND table, and the summary both PCs log. Free of Windows headers so the tests can use them.
// See lazy-sf2-recon: recon-notes §30.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The RND table's size (exe RND object +0x04, 4096 floats); the draw index is taken modulo this.</summary>
constexpr uint32_t kRndTableSize = 4096;

/// <summary>The decisions the creation pass makes with a draw, each keyed on its own.</summary>
enum class SpawnSite : uint8_t {
    FillerDensity = 1,  // a parked filler's Ground Object Density chance (density 1 or 2)
    Flight = 2,         // a flight's RandomChance (fillers too, after their density chance)
    Ground = 3,         // a ground group's RandomChance
    Placed = 4,         // a target area's placed record (key: area << 16 | placed index)
    HelpFlight = 5,     // the help flight's type, skin and name picks (key 0)
    PlayerCalls = 6,    // the player flight's call setup after the ground spawns (key 0)
};

/// <summary>
/// The RND draw index a decision starts from: a mix of the mission seed, the site and the key (the slot index, or the
/// placed record's key), so every PC that flies the same file with the same seed draws the same values there,
/// whatever was drawn before.
/// </summary>
inline uint32_t spawn_draw_index(uint32_t seed, SpawnSite site, uint32_t key) {
    uint32_t h = 0x811C9DC5u;
    const uint32_t words[3] = {seed, static_cast<uint32_t>(site), key};
    for (uint32_t w : words)
        for (int i = 0; i < 4; ++i) {
            h ^= (w >> (8 * i)) & 0xffu;
            h *= 16777619u;
        }
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h % kRndTableSize;
}

/// <summary>
/// The keyed decisions of one creation pass, in call order: the slot, the site, the draw index found there and the one
/// set. Gives each slot's creation draws (from one flight or ground decision to the next), for the manifest.
/// </summary>
class SpawnDrawLog {
public:
    struct Entry {
        int slot;
        SpawnSite site;
        uint32_t before, set;
    };
    void clear() {
        e_.clear();
        placed_ = 0;
    }
    void add(int slot, SpawnSite site, uint32_t before, uint32_t set) {
        if (site == SpawnSite::Placed) {
            ++placed_;
            return;  // ~10,000 a mission: counted only
        }
        if (e_.size() < kMax) e_.push_back(Entry{slot, site, before, set});
    }
    size_t decisions() const { return e_.size(); }
    size_t placed() const { return placed_; }
    size_t count(SpawnSite s) const {
        size_t n = 0;
        for (const Entry& x : e_) n += x.site == s;
        return n;
    }
    /// <summary>"slot:draws ..." for each keyed slot decision but the last (its draws end at no later decision):
    /// the draws made between this decision's set index and the next one's index found.</summary>
    std::string slot_draws() const {
        std::string out;
        char b[32];
        for (size_t i = 0; i + 1 < e_.size(); ++i) {
            std::snprintf(b, sizeof(b), "%s%d:%ld", out.empty() ? "" : " ", e_[i].slot,
                          static_cast<long>(static_cast<int32_t>(e_[i + 1].before - e_[i].set)));
            out += b;
        }
        return out;
    }

private:
    static constexpr size_t kMax = 16384;
    std::vector<Entry> e_;
    size_t placed_ = 0;
};

/// <summary>One character per slot record: '1' spawned (a formation id and members), '0' not.</summary>
inline std::string spawn_map(const std::vector<bool>& spawned) {
    std::string s;
    s.reserve(spawned.size());
    for (bool b : spawned) s += b ? '1' : '0';
    return s;
}

/// <summary>FNV-1a of the spawn map: equal on every PC whose creation pass spawned the same slots.</summary>
inline uint32_t spawn_map_hash(const std::string& map) {
    uint32_t h = 0x811C9DC5u;
    for (char c : map) {
        h ^= static_cast<uint8_t>(c);
        h *= 16777619u;
    }
    return h;
}

}  // namespace LazyWorks::SF2Patch::hooks
