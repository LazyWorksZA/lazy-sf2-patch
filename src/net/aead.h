#pragma once
// Sealed traffic: AES-256-GCM (Windows CNG) over every ENet payload after the password handshake. The wire is an 8 byte
// counter in clear, the ciphertext, then a 16 byte tag; the 12 byte nonce is a 4 byte lane id followed by the counter.
// A lane is one direction on one ENet channel, so a reliable retransmission never falls out of an unreliable replay window.
#include <cstddef>
#include <cstdint>
#include <utility>

#include "net/protocol.h"

namespace LazyWorks::SF2Patch::net {

inline constexpr size_t kSealCounterBytes = 8, kSealTagBytes = 16, kSealOverhead = kSealCounterBytes + kSealTagBytes;

/// <summary>AES-256-GCM with one key. Not thread safe (one owner thread per object).</summary>
class Aead {
public:
    Aead() = default;
    ~Aead() { reset(); }
    Aead(const Aead&) = delete;
    Aead& operator=(const Aead&) = delete;

    /// <summary>Takes a 32 byte key (the caller wipes its copy) and the base of the nonce's 4 byte lane id.</summary>
    bool init(const uint8_t key[32], uint32_t lane_base = 0);
    void reset();
    bool ready() const { return key_ != nullptr; }
    void swap(Aead& o) noexcept {
        std::swap(key_, o.key_);
        std::swap(lane_base_, o.lane_base_);
    }
    /// <summary>Writes counter, ciphertext and tag (n + kSealOverhead bytes) to out. Returns that size, 0 on failure.</summary>
    size_t seal(uint64_t counter, const uint8_t* in, size_t n, uint8_t* out, size_t cap, uint32_t lane = 0);
    /// <summary>Opens a sealed message. False for a wrong key, a changed byte or a short buffer; *counter, when given,
    /// is the message's counter (only meaningful on success).</summary>
    bool open(const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t* out_n, uint32_t lane = 0,
              uint64_t* counter = nullptr);

private:
    void* key_ = nullptr;  // BCRYPT_KEY_HANDLE
    uint32_t lane_base_ = 0;
};

/// <summary>The last 64 counters seen: a duplicate or an older one is refused, a reordered one within 64 is accepted.</summary>
class ReplayWindow {
public:
    /// <summary>Whether the counter would be accepted (no change).</summary>
    bool check(uint64_t counter) const;
    /// <summary>Accepts the counter once.</summary>
    bool accept(uint64_t counter);

private:
    uint64_t hi_ = 0, mask_ = 0;  // bit d: counter hi_ - d was seen
};

/// <summary>The two directions of one authenticated connection, with the counters and replay windows per channel.</summary>
class SecureLink {
public:
    /// <summary>The key each side sends with; the host's send key is the client's receive key.</summary>
    bool start(const uint8_t send_key[32], const uint8_t recv_key[32], bool is_host);
    void stop();
    bool active() const { return active_; }
    /// <summary>Exchanges two links (the host moves a connection between slots).</summary>
    void swap(SecureLink& o) noexcept {
        tx_.swap(o.tx_);
        rx_.swap(o.rx_);
        std::swap(tx_counter_, o.tx_counter_);
        std::swap(window_, o.window_);
        std::swap(active_, o.active_);
    }
    /// <summary>Seals one payload for a channel. Returns the sealed size, 0 on failure.</summary>
    size_t seal(uint8_t channel, const uint8_t* in, size_t n, uint8_t* out, size_t cap);
    /// <summary>Opens a payload received on a channel; a forged, damaged, replayed or foreign one is refused.</summary>
    bool open(uint8_t channel, const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t* out_n);

private:
    Aead tx_, rx_;
    uint64_t tx_counter_[kChannelCount] = {};
    ReplayWindow window_[kChannelCount];
    bool active_ = false;
};

}  // namespace LazyWorks::SF2Patch::net
