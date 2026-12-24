#pragma once
// When lazysf2-bot, as host, logs the head look a client's frames carry. Pure: callers pass the time in.
#include <cmath>

namespace LazyWorks::SF2Patch::bot {

/// <summary>
/// Decides which look lines to log: the first look, a move of 5 degrees or more (at most 4 a second), the settled
/// value after 0.5 s without change, "none" once when the look goes away, and the look returning.
/// </summary>
class LookLog {
public:
    enum class Act { Quiet, Look, None };
    static constexpr double kMoveDeg = 5.0, kMinGap = 0.25, kSettle = 0.5;

    /// <summary>One frame at time now (seconds): its look in degrees (positive = left), if it has one.</summary>
    Act feed(double now, bool has, double yaw, double pitch) {
        if (!has) {
            has_ = false;
            if (!logged_ || none_) return Act::Quiet;
            none_ = true;
            return Act::None;
        }
        if (!has_ || yaw != yaw_ || pitch != pitch_) changed_ = now;
        has_ = true;
        yaw_ = yaw;
        pitch_ = pitch;
        if (!logged_ || none_) return emit(now);
        if ((std::fabs(yaw - ly_) >= kMoveDeg || std::fabs(pitch - lp_) >= kMoveDeg) && now - at_ >= kMinGap)
            return emit(now);
        return poll(now);
    }

    /// <summary>The settle check, for a step without a frame.</summary>
    Act poll(double now) {
        if (!has_ || !logged_ || none_) return Act::Quiet;
        if ((yaw_ != ly_ || pitch_ != lp_) && now - changed_ >= kSettle && now - at_ >= kMinGap) return emit(now);
        return Act::Quiet;
    }

    /// <summary>The look to print after Act::Look.</summary>
    double yaw() const { return ly_; }
    double pitch() const { return lp_; }

private:
    Act emit(double now) {
        logged_ = true;
        none_ = false;
        ly_ = yaw_;
        lp_ = pitch_;
        at_ = now;
        return Act::Look;
    }
    bool has_ = false, logged_ = false, none_ = false;
    double yaw_ = 0, pitch_ = 0, ly_ = 0, lp_ = 0, changed_ = 0, at_ = 0;
};

}  // namespace LazyWorks::SF2Patch::bot
