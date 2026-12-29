// Online custom OST sharing over the game's own UDP P2P socket (no server involved): both runtimes multiplex small
// magic-tagged packets on the same connected/unconnected UDP socket the game uses against its opponent. The game
// never sees them (hle_net.cpp consumes them before returning to the guest). The peer with the smaller track SHA-256
// wins; if the other side lacks that file it is requested and fetched in 1000-byte chunks with ACK/bitmap retries.
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx::ost {

// Called by hle_net.cpp for every UDP datagram the guest receives. Returns true when the datagram was an OST control
// packet and must not be delivered to the game.
bool net_rx_datagram(int gfd, uint32_t ip_be, uint16_t port_be, bool connected, const uint8_t* data, size_t len);
// Called by hle_net.cpp for every UDP datagram the guest sends (keeps the peer endpoint fresh).
void net_tx_datagram(int gfd, uint32_t ip_be, uint16_t port_be, bool connected, const uint8_t* data, size_t len);
void net_socket_closed(int gfd);

// RTT of the peer-to-peer game connection, measured with PING/PONG packets on the same side-channel (the game
// never sees them). peer is true while a P2P endpoint has been active during the last few seconds.
struct PingSnapshot {
    bool peer = false;
    bool has_rtt = false;
    int rtt_ms = 0;
    uint64_t last_rtt_ns = 0;  // monotonic_ns of the last PONG, 0 if none
};
PingSnapshot ping_snapshot();

// Implemented in hle_net.cpp: sends through the guest's existing host UDP socket (same NAT mapping as the game).
bool net_send_from_guest(int gfd, uint32_t ip_be, uint16_t port_be, bool connected, const void* data, size_t len);

}  // namespace nx::ost
