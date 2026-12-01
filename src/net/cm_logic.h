#pragma once
// Lowering a jet's chaff or flare count across its dispensers. No game or Windows dependencies.
#include <cstdint>

namespace LazyWorks::SF2Patch::net {

/// <summary>Takes (sum - target) off the counts in order, never below 0. Returns the new sum; counts are unchanged when
/// the target is not below the current sum.</summary>
inline int cm_lower(int16_t* counts, int n, int target) {
    int sum = 0;
    for (int i = 0; i < n; ++i) sum += counts[i] > 0 ? counts[i] : 0;
    if (target < 0) target = 0;
    int cut = sum - target;
    if (cut <= 0) return sum;
    for (int i = 0; i < n && cut > 0; ++i) {
        const int take = counts[i] < cut ? (counts[i] > 0 ? counts[i] : 0) : cut;
        counts[i] = static_cast<int16_t>(counts[i] - take);
        cut -= take;
    }
    return target;
}

}  // namespace LazyWorks::SF2Patch::net
