#include "net/host_session.h"

#include <cmath>
#include <cstring>

#include "net/rate_policy.h"

namespace LazyWorks::SF2Patch::net {

void join_position(const double host_pos[3], double heading, int slot, double out[3]) {
    const double sh = std::sin(heading), ch = std::cos(heading);
    const double right = kJoinRight * (slot + 1), ahead = -kJoinBack;
    out[0] = host_pos[0] + ahead * sh + right * ch;
    out[1] = host_pos[1] + ahead * ch - right * sh;
    out[2] = host_pos[2];
}

bool SendTicker::due(double now) {
    if (!started_ || now < next_ - period_ || now - next_ > period_) {
        started_ = true;
        next_ = now + period_;
        return true;
    }
    if (now < next_) return false;
    next_ += period_;
    return true;
}

namespace {
// Receivers compare aircraft types: an unknown one is said as such, never left empty.
const char* known(const char* s) { return s && s[0] ? s : "unknown"; }
}  // namespace

void HostPeers::set_host(const char* callsign, const char* aircraft) {
    host_.id = 0;
    host_.seat = kNoSeat;
    set_str(host_.callsign, known(callsign));
    set_str(host_.aircraft, known(aircraft));
}

template <class M>
void HostPeers::send(uint8_t slot, uint32_t gen, const M& m, bool reliable) {
    uint8_t buf[kMaxMessage];
    const size_t n = encode(m, buf, sizeof(buf));
    if (!n || !core_.send(slot, gen, buf, n, reliable ? kChannelReliable : kChannelUnreliable, reliable)) ++send_fail_;
}

bool HostPeers::welcome(uint8_t slot, uint32_t gen, const WelcomeMsg& w, const char* callsign, const char* aircraft) {
    if (slot >= kMaxClients) return false;
    // States may pass from now on, and only then does the client learn it may send them.
    core_.set_welcomed(slot, gen, true);
    uint8_t buf[kMaxMessage];
    const size_t n = encode(w, buf, sizeof(buf));
    if (!n || !core_.send(slot, gen, buf, n, kChannelReliable, true)) {
        core_.set_welcomed(slot, gen, false);
        return false;
    }
    host_.seat = w.host_seat;
    send(slot, gen, host_, true);
    Peer& p = peers_[slot];
    p = Peer{};
    p.info.id = static_cast<uint16_t>(slot + 1);
    p.info.seat = w.seat;
    set_str(p.info.callsign, known(callsign));
    set_str(p.info.aircraft, known(aircraft));
    for (int s = 0; s < kMaxClients; ++s) {
        if (s == slot || !peers_[s].on) continue;
        send(slot, gen, peers_[s].info, true);
        send(static_cast<uint8_t>(s), peers_[s].gen, p.info, true);
    }
    p.on = true;
    p.gen = gen;
    forget_sent(slot);
    return true;
}

void HostPeers::leave(uint8_t slot, uint32_t gen, uint8_t reason, bool announce) {
    if (slot >= kMaxClients || !peers_[slot].on || peers_[slot].gen != gen) return;
    core_.set_welcomed(slot, gen, false);
    peers_[slot] = Peer{};
    forget_sent(slot);
    if (!announce) return;
    PeerLeftMsg m{};
    m.id = static_cast<uint16_t>(slot + 1);
    m.reason = reason;
    for (int s = 0; s < kMaxClients; ++s)
        if (peers_[s].on) send(static_cast<uint8_t>(s), peers_[s].gen, m, true);
}

int HostPeers::send_state(const uint8_t* data, size_t len, int except) {
    int n = 0;
    for (int s = 0; s < kMaxClients; ++s) {
        if (s == except || !peers_[s].on) continue;
        if (core_.send(static_cast<uint8_t>(s), peers_[s].gen, data, len, kChannelUnreliable, false)) ++n;
        else ++send_fail_;
    }
    return n;
}

void HostPeers::relay(uint8_t slot, const uint8_t* data, size_t len) {
    if (slot >= kMaxClients || !peers_[slot].on || len == 0 || len > sizeof(Peer::pending)) return;
    Peer& p = peers_[slot];
    if (p.pending_len) ++superseded_;
    std::memcpy(p.pending, data, len);
    p.pending_len = static_cast<uint8_t>(len);
}

int HostPeers::flush_relay() {
    int n = 0;
    for (int s = 0; s < kMaxClients; ++s) {
        Peer& p = peers_[s];
        if (!p.pending_len) continue;
        n += send_state(p.pending, p.pending_len, s);
        p.pending_len = 0;
        ++relayed_from_[s];
    }
    return n;
}

bool HostPeers::queue_frame(uint8_t slot, const JetFrame& f) {
    if (slot >= kMaxClients || !peers_[slot].on) return false;
    Peer& p = peers_[slot];
    if (p.frame_fresh) {
        if (!seq_newer(f.seq, p.frame.seq)) return false;
        ++frames_superseded_;
    }
    p.frame = f;
    p.frame.peer = static_cast<uint8_t>(slot + 1);
    p.frame_fresh = true;
    p.has_frame = true;
    return true;
}

void HostPeers::set_host_frame(const JetFrame& f) {
    if (host_fresh_) ++frames_superseded_;
    host_frame_ = f;
    host_frame_.peer = 0;
    host_fresh_ = true;
    host_has_ = true;
}

size_t HostPeers::batch_for(int slot, JetFrame out[kPeerFramesMax]) const {
    const Peer& to = peers_[slot];
    auto distance = [&](const JetFrame& f) { return frame_distance(to, f); };
    auto want = [&](int idx, const JetFrame& f) {
        if (to.sent_count[idx] && to.sent_seq[idx] == f.seq) return false;
        if (to.sent_count[idx] < static_cast<uint8_t>(kWarmSends)) return true;
        return tick_ - to.sent_tick[idx] >= static_cast<uint32_t>(frame_interval_ticks(distance(f)));
    };
    size_t n = 0;
    if (host_has_ && want(0, host_frame_)) out[n++] = host_frame_;
    for (int s = 0; s < kMaxClients && n < kPeerFramesMax; ++s)
        if (s != slot && peers_[s].on && peers_[s].has_frame && want(s + 1, peers_[s].frame)) out[n++] = peers_[s].frame;
    return n;
}

int HostPeers::flush_frames(uint32_t host_ms) {
    int sent = 0;
    for (int r = 0; r < kMaxClients; ++r) {
        Peer& to = peers_[r];
        if (!to.on) continue;
        JetFrame batch[kPeerFramesMax];
        const size_t n = batch_for(r, batch);
        if (n == 0) continue;
        uint8_t buf[kPeerFramesMaxWire];
        const size_t len = encode_peer_frames(to.batch_seq, host_ms, batch, n, buf, sizeof(buf));
        ++to.batch_seq;
        if (len && tap_) tap_(buf, len);
        if (len && core_.send_peer_frames(static_cast<uint8_t>(r), to.gen, buf, len)) {
            ++sent;
            for (size_t i = 0; i < n; ++i) {
                const int idx = batch[i].peer;
                if (to.sent_count[idx] < 255) ++to.sent_count[idx];
                to.sent_seq[idx] = batch[i].seq;
                // After the warm-up, count from the jet's phase so that its sends stay spread over the ticks.
                const uint32_t interval = static_cast<uint32_t>(frame_interval_ticks(frame_distance(to, batch[i])));
                const uint32_t phase = to.sent_count[idx] >= static_cast<uint8_t>(kWarmSends) ? (tick_ + static_cast<uint32_t>(idx) + static_cast<uint32_t>(r)) % interval : 0;
                to.sent_tick[idx] = tick_ - phase;
            }
        } else {
            ++frames_refused_;
        }
    }
    host_fresh_ = false;
    for (Peer& p : peers_) p.frame_fresh = false;
    ++tick_;
    return sent;
}

float HostPeers::frame_distance(const Peer& to, const JetFrame& f) {
    if (!to.has_frame) return 0.0f;
    double d2 = 0;
    for (int i = 0; i < 3; ++i) {
        const double d = (static_cast<double>(f.pos[i]) - to.frame.pos[i]) / 256.0;
        d2 += d * d;
    }
    return static_cast<float>(std::sqrt(d2));
}

void HostPeers::forget_sent(int slot) {
    for (Peer& p : peers_) p.sent_count[slot + 1] = 0;
}

int HostPeers::count() const {
    int n = 0;
    for (const Peer& p : peers_) n += p.on ? 1 : 0;
    return n;
}

}  // namespace LazyWorks::SF2Patch::net
