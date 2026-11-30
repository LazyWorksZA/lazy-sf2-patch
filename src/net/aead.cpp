#include "net/aead.h"

#include <windows.h>
#include <bcrypt.h>

#include <cstring>

namespace LazyWorks::SF2Patch::net {
namespace {

// One AES provider in GCM mode for the process; key handles are made from it and never outlive it.
BCRYPT_ALG_HANDLE gcm_provider() {
    static const BCRYPT_ALG_HANDLE h = [] {
        BCRYPT_ALG_HANDLE a = nullptr;
        if (BCryptOpenAlgorithmProvider(&a, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) return BCRYPT_ALG_HANDLE{};
        if (BCryptSetProperty(a, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                              sizeof(BCRYPT_CHAIN_MODE_GCM), 0) < 0) {
            BCryptCloseAlgorithmProvider(a, 0);
            return BCRYPT_ALG_HANDLE{};
        }
        return a;
    }();
    return h;
}

void put_be32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}
void put_be64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (56 - 8 * i));
}
uint64_t get_be64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

}  // namespace

bool Aead::init(const uint8_t key[32], uint32_t lane_base) {
    reset();
    BCRYPT_ALG_HANDLE alg = gcm_provider();
    if (!alg) return false;
    BCRYPT_KEY_HANDLE k = nullptr;
    if (BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, const_cast<PUCHAR>(key), 32, 0) < 0) return false;
    key_ = k;
    lane_base_ = lane_base;
    return true;
}

void Aead::reset() {
    if (key_) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(key_));
    key_ = nullptr;
}

size_t Aead::seal(uint64_t counter, const uint8_t* in, size_t n, uint8_t* out, size_t cap, uint32_t lane) {
    if (!key_ || !in || !out || n == 0 || n > 0xffff || cap < n + kSealOverhead) return 0;
    uint8_t nonce[12];
    put_be32(nonce, lane_base_ + lane);
    put_be64(nonce + 4, counter);
    put_be64(out, counter);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = sizeof(nonce);
    info.pbTag = out + kSealCounterBytes + n;
    info.cbTag = kSealTagBytes;
    ULONG got = 0;
    if (BCryptEncrypt(static_cast<BCRYPT_KEY_HANDLE>(key_), const_cast<PUCHAR>(in), static_cast<ULONG>(n), &info, nullptr, 0,
                      out + kSealCounterBytes, static_cast<ULONG>(n), &got, 0) < 0 ||
        got != n)
        return 0;
    return n + kSealOverhead;
}

bool Aead::open(const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t* out_n, uint32_t lane, uint64_t* counter) {
    if (out_n) *out_n = 0;
    if (!key_ || !in || !out || n <= kSealOverhead || n > 0xffff + kSealOverhead) return false;
    const size_t pn = n - kSealOverhead;
    if (cap < pn) return false;
    const uint64_t c = get_be64(in);
    uint8_t nonce[12];
    put_be32(nonce, lane_base_ + lane);
    put_be64(nonce + 4, c);
    uint8_t tag[kSealTagBytes];
    std::memcpy(tag, in + kSealCounterBytes + pn, kSealTagBytes);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = sizeof(nonce);
    info.pbTag = tag;
    info.cbTag = kSealTagBytes;
    ULONG got = 0;
    if (BCryptDecrypt(static_cast<BCRYPT_KEY_HANDLE>(key_), const_cast<PUCHAR>(in + kSealCounterBytes), static_cast<ULONG>(pn),
                      &info, nullptr, 0, out, static_cast<ULONG>(cap), &got, 0) < 0 ||
        got != pn) {
        SecureZeroMemory(out, pn);  // nothing unverified is left behind
        return false;
    }
    if (out_n) *out_n = pn;
    if (counter) *counter = c;
    return true;
}

bool ReplayWindow::check(uint64_t counter) const {
    if (counter == 0) return false;
    if (counter > hi_) return true;
    const uint64_t d = hi_ - counter;
    return d < 64 && !((mask_ >> d) & 1);
}

bool ReplayWindow::accept(uint64_t counter) {
    if (!check(counter)) return false;
    if (counter > hi_) {
        const uint64_t shift = counter - hi_;
        mask_ = shift >= 64 ? 0 : mask_ << shift;
        mask_ |= 1;
        hi_ = counter;
    } else {
        mask_ |= 1ull << (hi_ - counter);
    }
    return true;
}

// Lane ids: the direction (1 client to host, 2 host to client) in the top byte, the channel in the lowest.
bool SecureLink::start(const uint8_t send_key[32], const uint8_t recv_key[32], bool is_host) {
    stop();
    const uint32_t c2h = 0x01000000u, h2c = 0x02000000u;
    if (!tx_.init(send_key, is_host ? h2c : c2h) || !rx_.init(recv_key, is_host ? c2h : h2c)) {
        stop();
        return false;
    }
    active_ = true;
    return true;
}

void SecureLink::stop() {
    tx_.reset();
    rx_.reset();
    for (uint64_t& c : tx_counter_) c = 0;
    for (ReplayWindow& w : window_) w = ReplayWindow{};
    active_ = false;
}

size_t SecureLink::seal(uint8_t channel, const uint8_t* in, size_t n, uint8_t* out, size_t cap) {
    if (!active_ || channel >= kChannelCount) return 0;
    return tx_.seal(++tx_counter_[channel], in, n, out, cap, channel);
}

bool SecureLink::open(uint8_t channel, const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t* out_n) {
    if (out_n) *out_n = 0;
    if (!active_ || channel >= kChannelCount || n < kSealCounterBytes || !window_[channel].check(get_be64(in))) return false;
    uint64_t c = 0;
    if (!rx_.open(in, n, out, cap, out_n, channel, &c)) return false;  // the window moves only for a verified message
    return window_[channel].accept(c);
}

}  // namespace LazyWorks::SF2Patch::net
