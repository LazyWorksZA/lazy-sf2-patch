#pragma once
// The brief screen's go-back, posted once per open (no game calls; unit tested).
namespace LazyWorks::SF2Patch::brief {

/// <summary>A latch for the brief's go-back: a launch is seen every frame until the posted go-to runs, and a click may come
/// at the same time. take(now_ms) is true for the first caller only; if the post did nothing (a popup took it) and the brief is
/// still open 2 s later, it is true once more, then waits 2 s again. reset() when the screen opens again. Menu thread only.</summary>
struct LeaveOnce {
    static constexpr unsigned long long kRetryMs = 2000;
    bool take(unsigned long long now_ms) {
        if (posted_ && now_ms >= at_ && now_ms - at_ < kRetryMs) return false;  // a clock that went back counts as elapsed
        posted_ = true;
        at_ = now_ms;
        return true;
    }
    bool posted() const { return posted_; }
    void reset() { posted_ = false; }

private:
    bool posted_ = false;
    unsigned long long at_ = 0;
};

}  // namespace LazyWorks::SF2Patch::brief
