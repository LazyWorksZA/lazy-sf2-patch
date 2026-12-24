#pragma once
// The recorder's session state, free of Windows and game code: flight start and end calls map to what the recorder does.

namespace LazyWorks::SF2Patch::exporter {

enum class SessionState { Idle, Recording, Closing };

/// <summary>What a flight start asks for: close the recording that is still open, then open a new one.</summary>
struct SessionBegin {
    bool close_first;
};

class RecorderSession {
public:
    SessionState state() const { return state_; }

    /// <summary>A flight starts. A recording still open (an end that never came) is closed first.</summary>
    SessionBegin begin() {
        const SessionBegin r{state_ == SessionState::Recording};
        state_ = SessionState::Recording;
        return r;
    }

    /// <summary>A flight ends. True when a recording was open and must be closed now; false is a no-op.</summary>
    bool end() {
        if (state_ != SessionState::Recording) return false;
        state_ = SessionState::Closing;
        return true;
    }

    /// <summary>The recording is closed (after end(), or after the recorder gave up).</summary>
    void closed() { state_ = SessionState::Idle; }

private:
    SessionState state_ = SessionState::Idle;
};

}  // namespace LazyWorks::SF2Patch::exporter
