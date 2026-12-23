#pragma once
// The reference the netcode DLL holds while a multiplayer session is open (05-split.md, 4.2). The game's own reference to the DLL lasts
// until ExitDLL returns; the pin only matters if some path frees the module earlier. It is taken when a session starts and dropped when
// it has closed. It is never the last reference: the drop is made by a thread that holds its own reference (module_thread.h), so
// the code that returns from the drop cannot be unmapped by it. In winmm.dll, which never unloads, there is no pin.

namespace LazyWorks::SF2Patch::hooks {

enum class PinResult { Off, None, Taken, Held, TakeFailed, Dropped, DropFailed };

/// <summary>The system calls, replaceable in a test. drop returns false if the drop could not be made (then the reference is left).</summary>
struct SessionPinOps {
    bool (*take)(void** handle);
    bool (*drop)(void* handle);
};

class SessionPin {
public:
    SessionPin(const SessionPinOps& ops, bool enabled) : ops_(ops), enabled_(enabled) {}
    bool held() const { return held_; }

    PinResult take() {
        if (!enabled_) return PinResult::Off;
        if (held_) return PinResult::Held;
        if (!ops_.take(&handle_)) return PinResult::TakeFailed;
        held_ = true;
        return PinResult::Taken;
    }

    PinResult drop() {
        if (!enabled_) return PinResult::Off;
        if (!held_) return PinResult::None;
        held_ = false;  // whatever happens next, the pin is not dropped twice
        return ops_.drop(handle_) ? PinResult::Dropped : PinResult::DropFailed;
    }

private:
    SessionPinOps ops_;
    bool enabled_;
    bool held_ = false;
    void* handle_ = nullptr;
};

}  // namespace LazyWorks::SF2Patch::hooks
