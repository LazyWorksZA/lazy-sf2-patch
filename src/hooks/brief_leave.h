#pragma once
// The brief screen's go-back, posted once per open (no game calls; unit tested).
namespace LazyWorks::SF2Patch::brief {

/// <summary>A latch for the brief's go-back: a launch is seen every frame until the posted go-to runs, and a click may come
/// at the same time. take() is true for the first caller only; reset() when the screen opens again. Menu thread only.</summary>
struct LeaveOnce {
    bool take() {
        if (posted_) return false;
        posted_ = true;
        return true;
    }
    bool posted() const { return posted_; }
    void reset() { posted_ = false; }

private:
    bool posted_ = false;
};

}  // namespace LazyWorks::SF2Patch::brief
