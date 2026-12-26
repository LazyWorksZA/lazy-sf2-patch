#pragma once
// Which areas the host keeps awake for the joined players' jets (pure; base_wake.cpp does the game side).

namespace LazyWorks::SF2Patch::hooks {

struct WakeJet {
    double x, y;
};

/// <summary>Hold and Wake: call the original with moving = 0; Wake: do the wake step first.</summary>
enum class AreaStep { Stock, Hold, Wake };

/// <summary>jets: the joined players' jets. The game's test: d^2 - radius^2 &lt; wake^2 wakes, &lt;= sleep^2 keeps awake.</summary>
inline AreaStep area_step(bool moving, bool awake, double ax, double ay, double radius, const WakeJet* jets, int n, double wake,
                          double sleep) {
    if (!moving) return AreaStep::Stock;
    for (int i = 0; i < n; ++i) {
        const double dx = jets[i].x - ax, dy = jets[i].y - ay, d = dx * dx + dy * dy - radius * radius;
        if (awake ? d <= sleep * sleep : d < wake * wake) return awake ? AreaStep::Hold : AreaStep::Wake;
    }
    return AreaStep::Stock;
}

}  // namespace LazyWorks::SF2Patch::hooks
