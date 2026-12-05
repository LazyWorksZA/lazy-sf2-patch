#pragma once
// ENet glue for SecureLink: a payload is sealed into a packet when its connection is authenticated, and a received
// packet is opened before anything reads it. Before the password handshake completes the link is inactive and traffic
// stays in clear (the challenge, the answer, the proof and a refusal's Bye).
#include <enet/enet.h>

#include "net/aead.h"

namespace LazyWorks::SF2Patch::net {

/// <summary>The largest datagram payload ENet is set to accept (maximumPacketSize of the game client's host).</summary>
inline constexpr size_t kEnetMaxPacket = 1024;
/// <summary>The same for the hosts that carry the lobby's fetch connections (HostCore and MissionFetch): a RouteEdit (6000
/// bytes, sealed 6024) is the one message over a datagram; ENet fragments it on a reliable channel.</summary>
inline constexpr size_t kEnetMaxLobbyPacket = 8192;

/// <summary>A packet for the payload: sealed when the link is active, in clear otherwise. Null on failure.</summary>
inline ENetPacket* make_packet(SecureLink* link, uint8_t channel, const uint8_t* d, size_t n, enet_uint32 flags) {
    if (!link || !link->active()) return enet_packet_create(d, n, flags);
    ENetPacket* p = enet_packet_create(nullptr, n + kSealOverhead, flags);
    if (!p) return nullptr;
    if (link->seal(channel, d, n, p->data, p->dataLength) != n + kSealOverhead) {
        enet_packet_destroy(p);
        return nullptr;
    }
    return p;
}

/// <summary>The payload of a received packet: opened into buf when the link is active (false for one that does not
/// open), the packet's own bytes otherwise.</summary>
inline bool open_packet(SecureLink* link, uint8_t channel, const ENetPacket* p, uint8_t* buf, size_t cap,
                        const uint8_t** d, size_t* n) {
    if (!link || !link->active()) {
        *d = p->data;
        *n = p->dataLength;
        return true;
    }
    *d = buf;
    return link->open(channel, p->data, p->dataLength, buf, cap, n);
}

}  // namespace LazyWorks::SF2Patch::net
