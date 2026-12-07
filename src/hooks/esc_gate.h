#pragma once
// The host's two-press Esc: pure decision, no game. See lazy-sf2-recon: recon-notes §43.1.

namespace LazyWorks::SF2Patch::hooks {

/// <summary>While other pilots fly, the host's first Esc is swallowed and the next one within kWindow seconds ends the
/// flight. A call less than kSamePress after a swallowed one is the same key press seen twice (a down and an up, or
/// key repeat): swallowed without counting. Game thread.</summary>
class EscGate {
public:
    static constexpr double kWindow = 3.0;
    static constexpr double kSamePress = 0.15;

    /// <returns>true: pass the press on (end the flight); false: swallow it.</returns>
    bool press(double now, bool armed) {
        if (!armed) {
            pending_ = false;
            return true;
        }
        if (pending_ && now - first_ < kSamePress) return false;
        if (pending_ && now - first_ <= kWindow) {
            pending_ = false;
            return true;
        }
        pending_ = true;
        first_ = now;
        return false;
    }

private:
    bool pending_ = false;
    double first_ = 0;
};

}  // namespace LazyWorks::SF2Patch::hooks
