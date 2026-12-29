// Online custom OST sharing over the game's own UDP P2P socket. See custom_ost_net.h.
#include "custom_ost_net.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "../../android/importer/nxcrypto.h"
#include <nx/runtime.h>

#include "custom_ost.h"
#include "platform.h"

namespace nx::ost {
namespace {

using Clock = std::chrono::steady_clock;
uint64_t now_ns() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

constexpr uint8_t kMagic[8] = {'P', '4', 'O', 'S', 'T', '1', 0, 0};
constexpr uint8_t kProtoVersion = 2;  // 2 adds the BGM slot byte to ANNOUNCE (1 is still parsed)
// The slot byte holds 0..254 (0xFF = no slot), so the mapped slot table must stay below 255 entries.
constexpr size_t kHeader = 24;
constexpr uint16_t kChunk = 1000;  // 1024-byte UDP packets stay below a 1500-byte Ethernet MTU
constexpr uint32_t kMaxTrack = 32u * 1024u * 1024u;
constexpr size_t kSendWindow = 192;
constexpr uint64_t kAnnounceNs = 600'000'000ull;
constexpr uint64_t kRetransmitNs = 350'000'000ull;
constexpr uint64_t kPeerExpireNs = 30'000'000'000ull;

enum : uint8_t { kAnnounce = 1, kWant = 2, kData = 3, kAck = 4, kDone = 5, kPing = 6, kPong = 7 };

uint32_t fnv1a(const uint8_t* p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
uint16_t rd16(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(p[1]) << 8; }
uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
void wr16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
void wr32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

std::vector<uint8_t> make_packet(uint8_t type, const uint8_t* xfer_src, uint32_t seq, const uint8_t* payload,
                                 size_t plen) {
    std::vector<uint8_t> p(kHeader + plen);
    std::memcpy(p.data(), kMagic, 8);
    p[8] = type;
    p[9] = kProtoVersion;
    wr16(p.data() + 10, uint16_t(plen));
    uint32_t xfer = xfer_src ? rd32(xfer_src) : 0;
    wr32(p.data() + 12, xfer);
    wr32(p.data() + 16, seq);
    wr32(p.data() + 20, fnv1a(payload, plen));
    if (plen) std::memcpy(p.data() + kHeader, payload, plen);
    return p;
}

bool parse_packet(const uint8_t* d, size_t n, uint8_t& type, uint8_t& ver, uint32_t& xfer, uint32_t& seq,
                  const uint8_t*& payload, size_t& plen) {
    if (n < kHeader || std::memcmp(d, kMagic, 8) != 0 || (d[9] != 1 && d[9] != 2)) return false;
    type = d[8];
    ver = d[9];
    const size_t len = rd16(d + 10);
    if (len > n - kHeader) return false;
    xfer = rd32(d + 12);
    seq = rd32(d + 16);
    if (rd32(d + 20) != fnv1a(d + kHeader, len)) return false;
    payload = d + kHeader;
    plen = len;
    return true;
}

bool read_file_limited(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = nx::plat::fopen_utf8(path, "rb");
    if (!f) return false;
    bool ok = nx::plat::fseek64(f, 0, SEEK_END) == 0;
    const int64_t sz = ok ? nx::plat::ftell64(f) : 0;
    ok = ok && sz > 0 && sz <= int64_t(kMaxTrack) && nx::plat::fseek64(f, 0, SEEK_SET) == 0;
    if (ok) {
        out.resize(size_t(sz));
        ok = std::fread(out.data(), 1, out.size(), f) == out.size();
    }
    std::fclose(f);
    return ok;
}

bool load_cached_track(const uint8_t sha[32], std::vector<uint8_t>& out) {
    char hex[65];
    sha256_hex(sha, hex);
    for (const char* ext : {".mp3", ".wav", ".hca"}) {
        out.clear();
        const std::string path = nx::plat::data_root() + "/custom_ost/cache/" + hex + ext;
        if (!read_file_limited(path, out)) continue;
        uint8_t got[32];
        nxi::sha256(out.data(), out.size(), got);
        if (std::memcmp(got, sha, 32) == 0) return true;
    }
    out.clear();
    return false;
}

bool accept_peer() {
    static const bool on = [] {
        const char* e = std::getenv("NX_OST_ACCEPT_PEER");
        return !(e && e[0] == '0');
    }();
    return on;
}

uint32_t send_rate() {
    static const uint32_t r = [] {
        const char* e = std::getenv("NX_OST_NET_RATE");
        return uint32_t(std::clamp(e && *e ? std::atoi(e) : 800, 50, 1200));
    }();
    return r;
}

struct PeerKey {
    int gfd = -1;
    uint32_t ip = 0;  // network byte order
    uint16_t port = 0;  // network byte order
    bool operator<(const PeerKey& o) const {
        return std::tie(gfd, ip, port) < std::tie(o.gfd, o.ip, o.port);
    }
};

struct OutPacket {
    PeerKey key;
    bool connected = false;
    std::vector<uint8_t> data;
};

struct RxPacket {
    PeerKey key;
    std::vector<uint8_t> data;
};

struct Peer {
    PeerKey key;
    bool connected = false;
    uint64_t last_game_ns = 0, last_seen_ns = 0, last_announce_ns = 0;

    // Last track announced by the peer.
    bool has_peer_track = false;
    uint8_t peer_sha[32]{};
    uint32_t peer_size = 0;
    uint16_t peer_chunk = kChunk;
    std::string peer_name;
    int peer_slot = -1;
    uint64_t peer_announce_ns = 0;
    bool meta_sent = false;
    uint8_t meta_sha[32]{};
    int meta_slot = -2;

    // Serving our track to this peer.
    bool sending = false;
    uint8_t send_sha[32]{};
    uint32_t send_size = 0;
    uint16_t send_chunk = kChunk;
    size_t send_total = 0, send_base = 0, send_cursor = 0;
    std::vector<uint8_t> send_acked;
    std::vector<uint64_t> send_sent_ns;
    std::shared_ptr<const std::vector<uint8_t>> send_bytes;
    double send_tokens = 0;

    // Downloading the peer's track.
    bool downloading = false;
    uint8_t dl_sha[32]{};
    std::string dl_name;
    int dl_slot = -1;
    uint32_t dl_size = 0;
    uint16_t dl_chunk = kChunk;
    size_t dl_total = 0, dl_got_count = 0, dl_base = 0;
    std::vector<uint8_t> dl_buf;
    std::vector<uint8_t> dl_got;
    uint64_t dl_last_ack_ns = 0, dl_last_want_ns = 0, dl_last_rx_ns = 0;
    uint32_t dl_retries = 0;
    int dl_pct_logged = 0;

    // Peer-to-peer latency probe (PING/PONG on the OST side-channel; independent of custom OST being enabled).
    uint64_t last_ping_tx_ns = 0, ping_sent_ns = 0;
    uint32_t ping_nonce = 0;
};

struct FetchCheck {
    PeerKey key;
    uint8_t sha[32]{};
    std::string name;
    uint32_t size = 0;
    uint16_t chunk = kChunk;
    int slot = -1;
};

struct DoneDownload {
    PeerKey key;
    bool connected = false;
    std::string name;
    uint8_t sha[32]{};
    std::vector<uint8_t> bytes;
    int slot = -1;
};

struct PeerMeta {
    std::string name;
    int slot = -1;
};

struct NetState {
    std::mutex m;
    std::condition_variable cv;
    std::thread worker;
    bool started = false;
    std::map<PeerKey, Peer> peers;
    std::map<PeerKey, int> pending_obs;
    std::deque<RxPacket> rx;
    TrackInfo local;
    uint8_t local_sha[32]{};
    uint64_t local_poll_ns = 0;
    bool local_valid = false;
    int local_slot = -1;
    uint32_t ping_seq = 0;
    bool has_rtt = false;
    int rtt_ms = 0;
    uint64_t rtt_ns = 0;
};

NetState& state() {
    static NetState* s = new NetState();
    return *s;
}

void worker_loop();

void ensure_thread() {
    NetState& st = state();
    std::lock_guard lk(st.m);
    if (st.started) return;
    st.started = true;
    st.worker = std::thread(worker_loop);
    st.worker.detach();
}

void send_now(const PeerKey& key, bool connected, const std::vector<uint8_t>& data) {
    // Silent on transient failures; the next announce/WANT retries.
    net_send_from_guest(key.gfd, key.ip, key.port, connected, data.data(), data.size());
}

void queue_packet(std::vector<OutPacket>& out, const Peer& p, std::vector<uint8_t> pkt) {
    out.push_back(OutPacket{p.key, p.connected, std::move(pkt)});
}

std::vector<uint8_t> make_announce(const TrackInfo& t) {
    std::string name = t.name;
    if (name.size() > 120) {
        size_t n = 120;
        while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) n--;  // don't cut a UTF-8 sequence
        name.resize(n);
    }
    std::vector<uint8_t> pl(41 + name.size(), 0);
    wr32(pl.data() + 0, t.size);
    wr16(pl.data() + 4, kChunk);
    wr16(pl.data() + 6, uint16_t(name.size()));
    std::memcpy(pl.data() + 8, t.sha256, 32);
    std::memcpy(pl.data() + 40, name.data(), name.size());
    pl[40 + name.size()] = t.slot >= 0 && size_t(t.slot) < slot_count() ? uint8_t(t.slot) : uint8_t(0xFF);
    return make_packet(kAnnounce, t.sha256, 0, pl.data(), pl.size());
}

std::vector<uint8_t> make_want(const uint8_t sha[32]) {
    return make_packet(kWant, sha, 0, sha, 32);
}
std::vector<uint8_t> make_done(const uint8_t sha[32]) {
    return make_packet(kDone, sha, 0, sha, 32);
}

void start_download_locked(Peer& peer, const FetchCheck& f) {
    if (f.size == 0 || f.size > kMaxTrack || f.chunk < 256 || f.chunk > kChunk) return;
    peer.downloading = true;
    std::memcpy(peer.dl_sha, f.sha, 32);
    peer.dl_name = f.name.empty() ? "peer-track" : f.name;
    peer.dl_slot = f.slot;
    peer.dl_size = f.size;
    peer.dl_chunk = f.chunk;
    peer.dl_total = (size_t(f.size) + f.chunk - 1) / f.chunk;
    peer.dl_buf.assign(f.size, 0);
    peer.dl_got.assign(peer.dl_total, 0);
    peer.dl_got_count = 0;
    peer.dl_base = 0;
    peer.dl_last_ack_ns = 0;
    peer.dl_last_want_ns = 0;
    peer.dl_last_rx_ns = now_ns();
    peer.dl_pct_logged = 0;
    char hex[65];
    sha256_hex(f.sha, hex);
    ::nx::log("ost-net: downloading '%s' (%u bytes, %zu chunks) sha=%s...", peer.dl_name.c_str(), f.size,
              peer.dl_total, hex);
}

void worker_loop() {
    NetState& st = state();
    while (true) {
        {
            std::unique_lock lk(st.m);
            st.cv.wait_for(lk, std::chrono::milliseconds(5));
        }
        const uint64_t now = now_ns();
        // Refresh the local track outside the network lock (it takes the OST player's lock).
        if (now - st.local_poll_ns > 10'000'000ull) {
            st.local_poll_ns = now;
            TrackInfo lt = nx::ost::current_track();
            std::lock_guard lk(st.m);
            bool changed = (lt.valid != st.local_valid);
            if (lt.valid && st.local_valid && std::memcmp(lt.sha256, st.local_sha, 32) != 0) changed = true;
            if (lt.valid && st.local_valid && lt.bytes != st.local.bytes) changed = true;
            if (lt.valid && st.local_valid && lt.slot != st.local_slot) changed = true;
            st.local = lt;
            st.local_valid = lt.valid;
            st.local_slot = lt.valid ? lt.slot : -1;
            if (lt.valid) {
                std::memcpy(st.local_sha, lt.sha256, 32);
                if (changed && lt.size) {
                    char hex[65];
                    sha256_hex(lt.sha256, hex);
                    ::nx::log("ost-net: local track now '%s' (slot %d, %u bytes, sha=%s...)", lt.name.c_str(),
                              lt.slot, lt.size, hex);
                }
            }
            if (changed) {
                for (auto& [k, p] : st.peers) {
                    p.sending = false;          // renegotiate/retransfer on the new sha
                    p.last_announce_ns = 0;     // announce the new track right away
                }
            }
        }

        std::vector<OutPacket> out;
        std::vector<FetchCheck> fetches;
        std::vector<DoneDownload> dones;
        std::vector<PeerMeta> metas;

        {
            std::lock_guard lk(st.m);
            // Drain incoming OST packets.
            std::deque<RxPacket> incoming;
            incoming.swap(st.rx);
            for (RxPacket& rp : incoming) {
                auto it = st.peers.find(rp.key);
                if (it == st.peers.end()) continue;
                Peer& peer = it->second;
                peer.last_seen_ns = now;
                uint8_t type = 0, ver = 0;
                uint32_t xfer = 0, seq = 0;
                const uint8_t* pl = nullptr;
                size_t plen = 0;
                if (!parse_packet(rp.data.data(), rp.data.size(), type, ver, xfer, seq, pl, plen)) continue;
                if (type == kAnnounce) {
                    if (plen < 40) continue;
                    const uint32_t size = rd32(pl);
                    const uint16_t chunk = rd16(pl + 4);
                    const uint16_t name_len = rd16(pl + 6);
                    const uint8_t* sha = pl + 8;
                    if (size == 0 || size > kMaxTrack || chunk < 256 || chunk > kChunk || name_len > 120 ||
                        plen < 40 + name_len + (ver >= 2 ? 1 : 0))
                        continue;
                    int slot = -1;
                    if (ver >= 2) {
                        const uint8_t sb = pl[40 + name_len];
                        slot = size_t(sb) < slot_count() ? int(sb) : -1;
                    }
                    const bool new_track = !peer.has_peer_track || std::memcmp(peer.peer_sha, sha, 32) != 0;
                    const bool slot_changed = peer.peer_slot != slot;
                    peer.has_peer_track = true;
                    std::memcpy(peer.peer_sha, sha, 32);
                    peer.peer_size = size;
                    peer.peer_chunk = chunk;
                    peer.peer_name.assign(reinterpret_cast<const char*>(pl + 40), name_len);
                    peer.peer_slot = slot;
                    peer.peer_announce_ns = now;
                    if (new_track || slot_changed) {
                        char hex[65];
                        sha256_hex(sha, hex);
                        ::nx::log("ost-net: peer offers '%s' (slot %d, %u bytes, sha=%s...)", peer.peer_name.c_str(),
                                  slot, size, hex);
                    }
                    // Negotiation: same track -> nothing; different tracks -> smaller SHA-256 wins.
                    bool peer_wins = false;
                    if (!st.local_valid || std::memcmp(sha, st.local_sha, 32) != 0) {
                        if (st.local_valid) peer_wins = sha256_less(sha, st.local_sha);
                        else peer_wins = accept_peer();
                        if (!accept_peer() && !st.local_valid) peer_wins = false;
                    }
                    if (peer_wins) {
                        // Show the peer's title in the UI as soon as the metadata arrives, before the transfer.
                        if (!peer.meta_sent || peer.meta_slot != slot || std::memcmp(peer.meta_sha, sha, 32) != 0) {
                            peer.meta_sent = true;
                            peer.meta_slot = slot;
                            std::memcpy(peer.meta_sha, sha, 32);
                            metas.push_back(PeerMeta{peer.peer_name, slot});
                        }
                        if (size != 0 && chunk >= 256 && chunk <= kChunk) {
                            FetchCheck f;
                            f.key = peer.key;
                            std::memcpy(f.sha, sha, 32);
                            f.name = peer.peer_name;
                            f.size = size;
                            f.chunk = chunk;
                            f.slot = slot;
                            fetches.push_back(f);
                        }
                    }
                } else if (type == kWant) {
                    if (plen != 32 || !st.local_valid || !st.local.bytes) continue;
                    if (std::memcmp(pl, st.local_sha, 32) != 0) continue;
                    if (!peer.sending || std::memcmp(peer.send_sha, st.local_sha, 32) != 0) {
                        peer.sending = true;
                        std::memcpy(peer.send_sha, st.local_sha, 32);
                        peer.send_size = st.local.size;
                        peer.send_chunk = kChunk;
                        peer.send_total = (size_t(st.local.size) + kChunk - 1) / kChunk;
                        peer.send_base = 0;
                        peer.send_cursor = 0;
                        peer.send_acked.assign(peer.send_total, 0);
                        peer.send_sent_ns.assign(peer.send_total, 0);
                        peer.send_bytes = st.local.bytes;
                        peer.send_tokens = 0;
                        ::nx::log("ost-net: peer requested '%s' (%zu chunks) -> sending", st.local.name.c_str(),
                                  peer.send_total);
                    }
                } else if (type == kData) {
                    if (!peer.downloading || xfer != rd32(peer.dl_sha)) continue;
                    if (seq >= peer.dl_total) continue;
                    const size_t off = size_t(seq) * peer.dl_chunk;
                    const size_t want_len = std::min<size_t>(peer.dl_chunk, size_t(peer.dl_size) - off);
                    if (plen != want_len) continue;
                    if (!peer.dl_got[seq]) {
                        std::memcpy(peer.dl_buf.data() + off, pl, plen);
                        peer.dl_got[seq] = 1;
                        peer.dl_got_count++;
                    }
                    peer.dl_last_rx_ns = now;
                    while (peer.dl_base < peer.dl_total && peer.dl_got[peer.dl_base]) peer.dl_base++;
                    const int pct = int(peer.dl_got_count * 100 / std::max<size_t>(1, peer.dl_total));
                    if (pct >= peer.dl_pct_logged + 25 || pct == 100) {
                        peer.dl_pct_logged = pct;
                        ::nx::log("ost-net: download %d%% (%zu/%zu chunks)", pct, peer.dl_got_count, peer.dl_total);
                    }
                    if (peer.dl_got_count == peer.dl_total) {
                        DoneDownload d;
                        d.key = peer.key;
                        d.connected = peer.connected;
                        d.name = peer.dl_name;
                        d.slot = peer.dl_slot;
                        std::memcpy(d.sha, peer.dl_sha, 32);
                        d.bytes = std::move(peer.dl_buf);
                        dones.push_back(std::move(d));
                        peer.downloading = false;
                        peer.dl_buf.clear();
                        peer.dl_buf.shrink_to_fit();
                        peer.dl_got.clear();
                        peer.dl_got.shrink_to_fit();
                    }
                } else if (type == kAck) {
                    if (!peer.sending || plen < 4) continue;
                    if (xfer != rd32(peer.send_sha)) continue;
                    const uint32_t next = rd32(pl);
                    if (next > peer.send_total) continue;
                    for (size_t c = peer.send_base; c < next; c++) peer.send_acked[c] = 1;
                    // 32-byte bitmap for chunks next..next+255.
                    for (size_t k = 4; k < plen && k < 36; k++) {
                        const uint8_t bits = pl[k];
                        if (!bits) continue;
                        for (int b = 0; b < 8; b++) {
                            if (!(bits & (1u << b))) continue;
                            const size_t idx = size_t(next) + (k - 4) * 8 + size_t(b);
                            if (idx < peer.send_total) peer.send_acked[idx] = 1;
                        }
                    }
                    while (peer.send_base < peer.send_total && peer.send_acked[peer.send_base]) peer.send_base++;
                    if (peer.send_base >= peer.send_total) {
                        ::nx::log("ost-net: peer received '%s' completely", st.local.name.c_str());
                        peer.sending = false;
                    }
                } else if (type == kDone) {
                    if (!peer.sending || plen < 32 || std::memcmp(pl, peer.send_sha, 32) != 0) continue;
                    for (auto& a : peer.send_acked) a = 1;
                    peer.send_base = peer.send_total;
                    peer.sending = false;
                    ::nx::log("ost-net: peer confirmed track '%s'", st.local.name.c_str());
                } else if (type == kPing) {
                    // Echo the nonce in the sequence field; no payload needed.
                    queue_packet(out, peer, make_packet(kPong, nullptr, seq, nullptr, 0));
                } else if (type == kPong) {
                    if (seq == peer.ping_nonce && peer.ping_sent_ns) {
                        const uint64_t rtt = now > peer.ping_sent_ns ? now - peer.ping_sent_ns : 0;
                        st.rtt_ns = now;
                        st.rtt_ms = int((rtt + 500'000ull) / 1'000'000ull);
                        st.has_rtt = true;
                        peer.ping_sent_ns = 0;
                    }
                }
            }

            // Expire old peers and run periodic announce/send/receive work.
            bool any_peer = false;
            for (auto it = st.peers.begin(); it != st.peers.end();) {
                Peer& peer = it->second;
                const uint64_t seen = std::max(peer.last_game_ns, peer.last_seen_ns);
                if (now > seen && now - seen > kPeerExpireNs) {
                    ::nx::log("ost-net: peer expired (fd %d)", peer.key.gfd);
                    it = st.peers.erase(it);
                    continue;
                }
                if (now <= seen || now - seen <= 5'000'000'000ull) any_peer = true;
                // One latency probe every 500 ms per peer; pongs update the shared RTT shown by the F1 panel.
                if (now - peer.last_ping_tx_ns >= 500'000'000ull) {
                    peer.last_ping_tx_ns = now;
                    peer.ping_sent_ns = now;
                    peer.ping_nonce = ++st.ping_seq;
                    queue_packet(out, peer, make_packet(kPing, nullptr, peer.ping_nonce, nullptr, 0));
                }
                if (st.local_valid && st.local.bytes && st.local.size && now - peer.last_announce_ns >= kAnnounceNs) {
                    peer.last_announce_ns = now;
                    queue_packet(out, peer, make_announce(st.local));
                }
                if (peer.downloading) {
                    // Keep the sender informed: cumulative base + 256-bit received bitmap.
                    if (now - peer.dl_last_ack_ns >= 25'000'000ull) {
                        peer.dl_last_ack_ns = now;
                        std::vector<uint8_t> ack(36, 0);
                        wr32(ack.data(), uint32_t(peer.dl_base));
                        for (size_t i = peer.dl_base; i < peer.dl_total && i < peer.dl_base + 256; i++) {
                            if (!peer.dl_got[i]) continue;
                            const size_t rel = i - peer.dl_base;
                            ack[4 + rel / 8] |= uint8_t(1u << (rel % 8));
                        }
                        queue_packet(out, peer, make_packet(kAck, peer.dl_sha, uint32_t(peer.dl_base), ack.data(), ack.size()));
                    }
                    if (now - peer.dl_last_want_ns >= 500'000'000ull) {
                        peer.dl_last_want_ns = now;
                        queue_packet(out, peer, make_want(peer.dl_sha));
                    }
                    if (now > peer.dl_last_rx_ns && now - peer.dl_last_rx_ns > 8'000'000'000ull) {
                        if (++peer.dl_retries > 3) {
                            ::nx::log("ost-net: download timed out (%u retries)", peer.dl_retries - 1);
                            peer.downloading = false;
                            peer.dl_buf.clear();
                            peer.dl_got.clear();
                        } else {
                            peer.dl_last_want_ns = 0;
                            peer.dl_last_rx_ns = now;
                        }
                    }
                }
                if (peer.sending && peer.send_bytes && peer.send_total) {
                    const double dt = 0.005;
                    peer.send_tokens = std::min(4.0, peer.send_tokens + double(send_rate()) * dt);
                    const size_t end = std::min(peer.send_total, peer.send_base + kSendWindow);
                    while (peer.send_tokens >= 1.0 && peer.send_base < end) {
                        size_t pick = peer.send_total;
                        for (size_t n = 0; n < kSendWindow; n++) {
                            const size_t idx = peer.send_base + ((peer.send_cursor + n) % std::max<size_t>(1, end - peer.send_base));
                            if (idx >= end) continue;
                            if (peer.send_acked[idx]) continue;
                            if (peer.send_sent_ns[idx] && now - peer.send_sent_ns[idx] < kRetransmitNs) continue;
                            pick = idx;
                            peer.send_cursor = idx + 1;
                            break;
                        }
                        if (pick >= peer.send_total) {
                            peer.send_tokens = std::min(peer.send_tokens, 1.0);
                            break;
                        }
                        const size_t off = pick * peer.send_chunk;
                        const size_t len = std::min<size_t>(peer.send_chunk, size_t(peer.send_size) - off);
                        if (off + len > peer.send_bytes->size()) {
                            peer.sending = false;
                            break;
                        }
                        peer.send_sent_ns[pick] = now;
                        peer.send_tokens -= 1.0;
                        queue_packet(out, peer, make_packet(kData, peer.send_sha, uint32_t(pick),
                                                            peer.send_bytes->data() + off, len));
                    }
                }
                ++it;
            }
            if (!any_peer) {
                st.has_rtt = false;
                st.rtt_ms = 0;
                st.rtt_ns = 0;
            }

            if (fetches.empty() && dones.empty()) {
                // Nothing else to do outside the lock.
            }
        }

        // Send what the tick produced.
        for (const OutPacket& p : out) send_now(p.key, p.connected, p.data);
        for (const PeerMeta& m : metas) nx::ost::note_peer_meta(m.name, m.slot);

        // Cache-hit adoption or starting a download (file I/O + player lock outside the network lock).
        for (const FetchCheck& f : fetches) {
            {
                std::lock_guard lk(st.m);
                if (st.local_valid && std::memcmp(st.local_sha, f.sha, 32) == 0) continue;  // already have it
            }
            std::vector<uint8_t> cached;
            if (load_cached_track(f.sha, cached)) {
                auto sp = std::make_shared<std::vector<uint8_t>>(std::move(cached));
                use_peer_track(f.name, sp, f.slot);
                ::nx::log("ost-net: using cached peer track '%s' (slot %d)", f.name.c_str(), f.slot);
                continue;
            }
            OutPacket want_pkt;
            bool send_want = false;
            {
                std::lock_guard lk(st.m);
                auto it = st.peers.find(f.key);
                if (it == st.peers.end()) continue;
                Peer& peer = it->second;
                if (std::memcmp(peer.peer_sha, f.sha, 32) != 0) continue;
                if (st.local_valid && std::memcmp(st.local_sha, f.sha, 32) == 0) continue;
                if (st.local_valid && !sha256_less(f.sha, st.local_sha)) continue;  // peer no longer wins
                if (!peer.downloading || std::memcmp(peer.dl_sha, f.sha, 32) != 0) {
                    FetchCheck fc = f;
                    start_download_locked(peer, fc);
                    peer.dl_last_want_ns = now;
                    want_pkt = OutPacket{peer.key, peer.connected, make_want(f.sha)};
                    send_want = true;
                }
            }
            if (send_want) send_now(want_pkt.key, want_pkt.connected, want_pkt.data);
        }

        // Finished downloads: verify SHA-256, cache, switch the local track, confirm to the peer.
        for (DoneDownload& d : dones) {
            uint8_t got[32];
            nxi::sha256(d.bytes.data(), d.bytes.size(), got);
            if (std::memcmp(got, d.sha, 32) != 0) {
                char hex[65], hex2[65];
                sha256_hex(d.sha, hex);
                sha256_hex(got, hex2);
                ::nx::log("ost-net: downloaded track sha mismatch (want %s got %s), retrying", hex, hex2);
                continue;
            }
            auto sp = std::make_shared<std::vector<uint8_t>>(std::move(d.bytes));
            cache_peer_track(d.sha, *sp);
            use_peer_track(d.name, sp, d.slot);
            char hex[65];
            sha256_hex(d.sha, hex);
            ::nx::log("ost-net: peer track '%s' downloaded, verified and cached (slot %d, sha=%s)", d.name.c_str(),
                      d.slot, hex);
            send_now(d.key, d.connected, make_done(d.sha));
        }
    }
}

}  // namespace

bool net_rx_datagram(int gfd, uint32_t ip_be, uint16_t port_be, bool connected, const uint8_t* data, size_t len) {
    if (!data || !len) return false;
    if (len >= 8 && std::memcmp(data, kMagic, 8) == 0) {
        // Always swallow magic-looking packets, even malformed ones, so the game never sees them.
        ensure_thread();
        NetState& st = state();
        uint8_t type = 0, ver = 0;
        uint32_t xfer = 0, seq = 0;
        const uint8_t* pl = nullptr;
        size_t plen = 0;
        if (!parse_packet(data, len, type, ver, xfer, seq, pl, plen)) return true;
        const PeerKey key{gfd, ip_be, port_be};
        std::lock_guard lk(st.m);
        auto it = st.peers.find(key);
        if (it == st.peers.end()) {
            Peer p;
            p.key = key;
            p.connected = connected;
            p.last_game_ns = p.last_seen_ns = now_ns();
            it = st.peers.emplace(key, std::move(p)).first;
        } else {
            it->second.last_seen_ns = now_ns();
        }
        RxPacket rp;
        rp.key = key;
        rp.data.assign(data, data + len);
        st.rx.push_back(std::move(rp));
        st.cv.notify_all();
        return true;
    }
    ensure_thread();
    NetState& st = state();
    const PeerKey key{gfd, ip_be, port_be};
    const uint64_t now = now_ns();
    std::lock_guard lk(st.m);
    auto it = st.peers.find(key);
    if (it != st.peers.end()) {
        it->second.last_game_ns = now;
        if (connected) it->second.connected = true;
        return false;
    }
    // NAT probes are 16-27 bytes; real P2P game packets are 72/216/1000 bytes. Two large datagrams identify the peer.
    if (len >= 48) {
        const int n = ++st.pending_obs[key];
        if (n >= 2) {
            Peer p;
            p.key = key;
            p.connected = connected;
            p.last_game_ns = p.last_seen_ns = now;
            st.peers.emplace(key, std::move(p));
            st.pending_obs.erase(key);
            st.cv.notify_all();
            char ip[32];
            std::snprintf(ip, sizeof ip, "%u.%u.%u.%u", ip_be & 255, (ip_be >> 8) & 255, (ip_be >> 16) & 255,
                          ip_be >> 24);
            ::nx::log("ost-net: P2P peer %s:%u on guest fd %d", ip, unsigned(port_be), gfd);
        }
    }
    return false;
}

void net_tx_datagram(int gfd, uint32_t ip_be, uint16_t port_be, bool connected, const uint8_t* data, size_t len) {
    if (!data || len < 48) return;
    ensure_thread();
    NetState& st = state();
    const PeerKey key{gfd, ip_be, port_be};
    const uint64_t now = now_ns();
    std::lock_guard lk(st.m);
    auto it = st.peers.find(key);
    if (it != st.peers.end()) {
        it->second.last_game_ns = now;
        if (connected) it->second.connected = true;
        return;
    }
    const int n = ++st.pending_obs[key];
    if (n >= 2) {
        Peer p;
        p.key = key;
        p.connected = connected;
        p.last_game_ns = p.last_seen_ns = now;
        st.peers.emplace(key, std::move(p));
        st.pending_obs.erase(key);
        st.cv.notify_all();
    }
}

PingSnapshot ping_snapshot() {
    NetState& st = state();
    const uint64_t now = now_ns();
    std::lock_guard lk(st.m);
    bool peer = false;
    for (const auto& kv : st.peers) {
        const uint64_t seen = std::max(kv.second.last_game_ns, kv.second.last_seen_ns);
        if (now <= seen || now - seen <= 5'000'000'000ull) {
            peer = true;
            break;
        }
    }
    PingSnapshot out;
    out.peer = peer;
    out.has_rtt = peer && st.has_rtt;
    out.rtt_ms = out.has_rtt ? st.rtt_ms : 0;
    out.last_rtt_ns = out.has_rtt ? st.rtt_ns : 0;
    return out;
}

void net_socket_closed(int gfd) {
    NetState& st = state();
    std::lock_guard lk(st.m);
    for (auto it = st.peers.begin(); it != st.peers.end();) {
        if (it->first.gfd == gfd) it = st.peers.erase(it);
        else ++it;
    }
    for (auto it = st.pending_obs.begin(); it != st.pending_obs.end();) {
        if (it->first.gfd == gfd) it = st.pending_obs.erase(it);
        else ++it;
    }
}

}  // namespace nx::ost
