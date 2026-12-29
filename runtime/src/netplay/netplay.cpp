// Rollback netplay: UDP input exchange, prediction and reconciliation on top of the rewind engine.
//
// Host (NX_NET_HOST=1) binds NX_NET_PORT (default 27015); client (NX_NET_JOIN=ip) joins it. Both may instead
// connect through the private relay (NX_NET_RELAY=ip:port, NX_NET_ROOM=name). Before the guest boots they exchange
// the deterministic-mode seed, start the guest at (approximately) the same instant, and from then on:
//   - before a fight the simulation is lockstepped with a small input delay (menus stay identical on both peers);
//   - in a fight every frame is applied with the local input and the real remote input if known, else the last
//     real remote input (prediction). When a late real remote input contradicts what was used, the rewind engine
//     rolls back to that frame's snapshot and re-simulates with the corrected inputs.
// The wires are netplay_proto.h (NXNP) and relay_proto.h (RLY\x01).
#include "netplay.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
constexpr sock_t INVALID_SOCK = INVALID_SOCKET;
#define sock_close(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
constexpr sock_t INVALID_SOCK = -1;
#define sock_close(s) close(s)
#endif

#include <nx/runtime.h>

#include "audio_control.h"
#include "determinism.h"
#include "hid_input.h"
#include "platform.h"
#include "relay_proto.h"
#include "netplay_proto.h"
#include "rewind.h"

namespace nx::netplay {

namespace {

constexpr uint64_t kMenuAlignWaitNs = 100'000'000ull;
constexpr uint64_t kStartAlignNs = 150'000'000ull;
constexpr uint64_t kHashDelay = 16;  // frames; > rewind window so confirmed states never change
constexpr int kMenuDelayDefault = 4;

std::atomic<bool> g_active{false};
std::atomic<bool> g_session_over{false};
std::atomic<int> g_host{0};
std::atomic<int> g_my_player{-1};
std::atomic<int> g_menu_delay{kMenuDelayDefault};
std::atomic<int> g_local_slot{0};
std::atomic<uint64_t> g_rtt_ns{0};
std::atomic<int> g_rollback_frames{0};
std::atomic<bool> g_in_battle{false};
std::atomic<uint64_t> g_last_packet_ns{0};
std::atomic<bool> g_net_stop{false};
std::atomic<uint32_t> g_local_seq{0};
std::atomic<uint64_t> g_my_save_hash{0};
std::atomic<uint64_t> g_peer_save_hash{0};
bool g_save_hash_logged = false;
bool g_end_logged = false;
uint64_t g_session_seed = 0;
bool g_verbose = false;

sock_t g_sock_v4 = INVALID_SOCK, g_sock_v6 = INVALID_SOCK;
sockaddr_storage g_peer_addr{};
socklen_t g_peer_addr_len = 0;
std::mutex g_sock_mtx;

struct RemoteSample {
    uint32_t frame;
    plat::PadState p;
};

struct RemoteHash {
    uint32_t frame;
    uint64_t hash;
};

std::mutex g_inbox_m;
std::vector<RemoteSample> g_inbox_samples;
std::vector<RemoteHash> g_inbox_hashes;

// Main-thread state.
std::map<uint64_t, plat::PadState> g_local;        // local samples by frame
std::map<uint64_t, plat::PadState> g_remote_real;  // real remote samples by frame
std::unordered_map<uint64_t, plat::PadState> g_step_cached;  // remote input chosen for a simulation attempt
std::unordered_map<uint64_t, plat::PadState> g_used_remote;  // remote input used when a frame was simulated
std::unordered_set<uint64_t> g_used_valid;
std::unordered_map<uint64_t, uint64_t> g_hashes;             // frame -> local state hash
std::unordered_map<uint64_t, uint64_t> g_peer_hashes;        // confirmed peer hashes waiting for comparison
bool g_battle_mode = false;
uint64_t g_battle_start_frame = 0;
uint64_t g_last_remote_frame = 0;
bool g_remote_frame_valid = false;
uint64_t g_rollbacks = 0, g_hash_ok = 0, g_desync = 0;
uint64_t g_overdue_logged = 0;
bool g_logged_wait = false;
bool g_provider_set = false;

bool send_peer(const void* data, size_t size);

// ---- save compatibility --------------------------------------------------------------------------------------
// Both peers should have the same saved data (menu categories/options/unlocks live in user/save*): a mismatch is
// logged loudly as a warning (the rollback session still runs; menus could differ if the saves diverge).
uint64_t compute_save_hash() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path user = fs::path(plat::data_root()) / "user";
    if (!fs::is_directory(user, ec)) return 0;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(user, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = it->path().filename().string();
        if (name.rfind("save", 0) != 0) continue;
        if (it->is_regular_file(ec)) {
            files.push_back(it->path());
        } else if (it->is_directory(ec)) {
            std::error_code ec2;
            for (fs::recursive_directory_iterator rit(it->path(), ec2), rend; !ec2 && rit != rend; rit.increment(ec2))
                if (rit->is_regular_file(ec2)) files.push_back(rit->path());
        }
    }
    std::sort(files.begin(), files.end());
    uint64_t h = 0xCBF29CE484222325ull;
    auto mix = [&h](const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        for (size_t k = 0; k < n; k++) h = (h ^ b[k]) * 0x100000001B3ull;
    };
    for (const fs::path& p : files) {
        std::string rel = p.lexically_relative(user).generic_string();
        mix(rel.data(), rel.size());
        std::ifstream in(p, std::ios::binary);
        if (!in) continue;
        char buf[8192];
        while (in) {
            in.read(buf, sizeof buf);
            std::streamsize got = in.gcount();
            if (got > 0) mix(buf, size_t(got));
        }
    }
    return files.empty() ? 0 : h;
}

void send_save_hash() {
    if (!g_active.load(std::memory_order_relaxed)) return;
    SaveHashMsg m{};
    m.hdr.magic = kMagic;
    m.hdr.type = kMsgSaveHash;
    m.hdr.seq = g_local_seq.fetch_add(1, std::memory_order_relaxed);
    m.hdr.frame = uint32_t(g_frame.load(std::memory_order_relaxed));
    m.hash = g_my_save_hash.load(std::memory_order_relaxed);
    send_peer(&m, sizeof m);
}

void finish_session(const char* why) {
    if (g_end_logged) return;
    g_end_logged = true;
    g_session_over = true;
    g_active = false;
    g_net_stop = true;
    g_rollback_frames.store(0, std::memory_order_relaxed);
    g_in_battle.store(false, std::memory_order_relaxed);
    log("netplay: session over (%s)", why);
    hid::set_input_provider(nullptr);
    rollback::set_boundary_hook(nullptr);
}

// ---- sockets --------------------------------------------------------------------------------------------------

bool sock_init() {
#if defined(_WIN32)
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;
#endif
}

void make_nonblocking(sock_t s) {
#if defined(_WIN32)
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
}

bool create_sockets() {
    g_sock_v4 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock_v4 != INVALID_SOCK) {
        int opt = 1;
        setsockopt(g_sock_v4, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof opt);
        make_nonblocking(g_sock_v4);
    }
    g_sock_v6 = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock_v6 != INVALID_SOCK) {
        int opt = 1;
        setsockopt(g_sock_v6, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof opt);
        setsockopt(g_sock_v6, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&opt), sizeof opt);
        make_nonblocking(g_sock_v6);
    }
    return g_sock_v4 != INVALID_SOCK || g_sock_v6 != INVALID_SOCK;
}

bool bind_sockets(uint16_t port) {
    bool ok = false;
    if (g_sock_v4 != INVALID_SOCK) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons(port);
        if (bind(g_sock_v4, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) ok = true;
    }
    if (g_sock_v6 != INVALID_SOCK) {
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_any;
        a.sin6_port = htons(port);
        if (bind(g_sock_v6, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) ok = true;
    }
    return ok;
}

void close_sockets() {
    if (g_sock_v4 != INVALID_SOCK) sock_close(g_sock_v4), g_sock_v4 = INVALID_SOCK;
    if (g_sock_v6 != INVALID_SOCK) sock_close(g_sock_v6), g_sock_v6 = INVALID_SOCK;
}

sock_t sock_for(const sockaddr_storage& a) { return a.ss_family == AF_INET6 ? g_sock_v6 : g_sock_v4; }

bool send_to_addr(const sockaddr_storage& addr, socklen_t len, const void* data, size_t size) {
    std::lock_guard lk(g_sock_mtx);
    sock_t s = sock_for(addr);
    if (s == INVALID_SOCK) return false;
    return sendto(s, reinterpret_cast<const char*>(data), int(size), 0, reinterpret_cast<const sockaddr*>(&addr), len) ==
           int(size);
}

bool send_peer(const void* data, size_t size) {
    std::lock_guard lk(g_sock_mtx);
    if (g_peer_addr_len == 0) return false;
    sock_t s = sock_for(g_peer_addr);
    if (s == INVALID_SOCK) return false;
    return sendto(s, reinterpret_cast<const char*>(data), int(size), 0,
                  reinterpret_cast<const sockaddr*>(&g_peer_addr), g_peer_addr_len) == int(size);
}

int recv_nowait(void* data, size_t max, sockaddr_storage* from, socklen_t* from_len) {
    fd_set rfds;
    FD_ZERO(&rfds);
    int max_fd = -1;
    if (g_sock_v4 != INVALID_SOCK) FD_SET(g_sock_v4, &rfds), max_fd = std::max(max_fd, int(g_sock_v4));
    if (g_sock_v6 != INVALID_SOCK) FD_SET(g_sock_v6, &rfds), max_fd = std::max(max_fd, int(g_sock_v6));
    if (max_fd < 0) return -1;
    timeval tv{0, 0};
    int ret = select(max_fd + 1, &rfds, nullptr, nullptr, &tv);
    if (ret <= 0) return 0;
    sock_t s = INVALID_SOCK;
    if (g_sock_v4 != INVALID_SOCK && FD_ISSET(g_sock_v4, &rfds)) s = g_sock_v4;
    else if (g_sock_v6 != INVALID_SOCK && FD_ISSET(g_sock_v6, &rfds)) s = g_sock_v6;
    if (s == INVALID_SOCK) return 0;
    *from_len = sizeof(sockaddr_storage);
    return int(recvfrom(s, reinterpret_cast<char*>(data), int(max), 0, reinterpret_cast<sockaddr*>(from), from_len));
}

bool same_addr(const sockaddr_storage& a, const sockaddr_storage& b) {
    if (a.ss_family != b.ss_family) return false;
    if (a.ss_family == AF_INET) {
        const auto* x = reinterpret_cast<const sockaddr_in*>(&a);
        const auto* y = reinterpret_cast<const sockaddr_in*>(&b);
        return x->sin_port == y->sin_port && x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    if (a.ss_family == AF_INET6) {
        const auto* x = reinterpret_cast<const sockaddr_in6*>(&a);
        const auto* y = reinterpret_cast<const sockaddr_in6*>(&b);
        return x->sin6_port == y->sin6_port && std::memcmp(&x->sin6_addr, &y->sin6_addr, sizeof x->sin6_addr) == 0;
    }
    return false;
}

std::string addr_str(const sockaddr_storage& a, socklen_t len) {
    char host[NI_MAXHOST] = {}, serv[NI_MAXSERV] = {};
    if (getnameinfo(reinterpret_cast<const sockaddr*>(&a), len, host, sizeof host, serv, sizeof serv,
                    NI_NUMERICHOST | NI_NUMERICSERV) != 0)
        return "?";
    return std::string(host) + ":" + serv;
}

bool resolve_endpoint(const std::string& host, int port, sockaddr_storage& out, socklen_t& out_len) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    std::string service = std::to_string(port);
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &res) != 0 || !res) return false;
    bool ok = false;
    for (addrinfo* ai = res; ai && !ok; ai = ai->ai_next) {
        if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6) continue;
        if (ai->ai_addrlen > sizeof(sockaddr_storage)) continue;
        std::memcpy(&out, ai->ai_addr, ai->ai_addrlen);
        out_len = socklen_t(ai->ai_addrlen);
        ok = true;
    }
    freeaddrinfo(res);
    return ok;
}

bool parse_ip_port(const char* spec, sockaddr_storage& out, socklen_t& out_len) {
    std::string s = spec;
    if (s.empty()) return false;
    std::string host, port_s;
    if (s[0] == '[') {
        size_t c = s.find(']');
        if (c == std::string::npos || c + 1 >= s.size() || s[c + 1] != ':') return false;
        host = s.substr(1, c - 1);
        port_s = s.substr(c + 2);
    } else {
        size_t c = s.rfind(':');
        if (c == std::string::npos) return false;
        host = s.substr(0, c);
        port_s = s.substr(c + 1);
    }
    char* end = nullptr;
    long port = std::strtol(port_s.c_str(), &end, 10);
    if (!end || *end || port <= 0 || port > 65535) return false;
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_NUMERICHOST;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port_s.c_str(), &hints, &res) != 0 || !res) return false;
    bool ok = false;
    for (addrinfo* ai = res; ai && !ok; ai = ai->ai_next) {
        if (ai->ai_addrlen > sizeof(sockaddr_storage)) continue;
        std::memcpy(&out, ai->ai_addr, ai->ai_addrlen);
        out_len = socklen_t(ai->ai_addrlen);
        ok = true;
    }
    freeaddrinfo(res);
    return ok;
}

uint64_t gen_seed() {
    if (const char* e = std::getenv("NX_DET_SEED"); e && *e) return std::strtoull(e, nullptr, 0);
    std::random_device rd;
    return (uint64_t(rd()) << 32) ^ uint64_t(rd()) ^ uint64_t(plat::monotonic_ns());
}

// ---- relay control --------------------------------------------------------------------------------------------

bool relay_register_host(const sockaddr_storage& relay, socklen_t relay_len, const std::string& room) {
    log("netplay: relay mode, hosting room '%s' via %s", room.c_str(), addr_str(relay, relay_len).c_str());
    char buf[2048];
    uint64_t t0 = plat::monotonic_ns(), last_send = 0;
    while (plat::monotonic_ns() - t0 < 2'000'000'000ull) {
        uint64_t now = plat::monotonic_ns();
        if (last_send == 0 || now - last_send >= 500'000'000ull) {
            last_send = now;
            relay::RegHostMsg m{};
            m.hdr.magic = relay::kRelayMagic;
            m.hdr.type = relay::kRegHost;
            m.hdr.seq = g_local_seq++;
            std::snprintf(m.room, sizeof m.room, "%s", room.c_str());
            send_to_addr(relay, relay_len, &m, sizeof m);
        }
        sockaddr_storage from{};
        socklen_t from_len = 0;
        int n = recv_nowait(buf, sizeof buf, &from, &from_len);
        if (n > 0) {
            relay::RelayHdr hdr;
            if (relay::relay_decode_hdr(buf, size_t(n), hdr)) {
                if (hdr.type == relay::kWaiting || hdr.type == relay::kPaired) {
                    log("netplay: relay registered host in room '%s'", room.c_str());
                    std::lock_guard lk(g_sock_mtx);
                    g_peer_addr = relay;
                    g_peer_addr_len = relay_len;
                    return true;
                }
                if (hdr.type == relay::kRefused) {
                    log("netplay: relay refused host room '%s' (already full)", room.c_str());
                    return false;
                }
            }
        } else {
            plat::sleep_ns(5'000'000);
        }
    }
    log("netplay: relay did not confirm host registration, going on");
    std::lock_guard lk(g_sock_mtx);
    g_peer_addr = relay;
    g_peer_addr_len = relay_len;
    return true;
}

bool relay_register_client(const sockaddr_storage& relay, socklen_t relay_len, const std::string& room) {
    log("netplay: relay mode, joining room '%s' via %s", room.c_str(), addr_str(relay, relay_len).c_str());
    char buf[2048];
    uint64_t t0 = plat::monotonic_ns(), last_send = 0;
    while (plat::monotonic_ns() - t0 < 30'000'000'000ull) {
        uint64_t now = plat::monotonic_ns();
        if (last_send == 0 || now - last_send >= 500'000'000ull) {
            last_send = now;
            relay::RegJoinMsg m{};
            m.hdr.magic = relay::kRelayMagic;
            m.hdr.type = relay::kRegJoin;
            m.hdr.seq = g_local_seq++;
            std::snprintf(m.room, sizeof m.room, "%s", room.c_str());
            send_to_addr(relay, relay_len, &m, sizeof m);
        }
        sockaddr_storage from{};
        socklen_t from_len = 0;
        int n = recv_nowait(buf, sizeof buf, &from, &from_len);
        if (n > 0) {
            relay::RelayHdr hdr;
            if (relay::relay_decode_hdr(buf, size_t(n), hdr)) {
                if (hdr.type == relay::kPaired) {
                    relay::PairedMsg pm;
                    if (relay::relay_decode(buf, size_t(n), pm)) {
                        log("netplay: relay paired us in room '%s'", pm.room);
                        std::lock_guard lk(g_sock_mtx);
                        g_peer_addr = relay;
                        g_peer_addr_len = relay_len;
                        return true;
                    }
                } else if (hdr.type == relay::kRefused) {
                    relay::StatusMsg sm;
                    if (relay::relay_decode(buf, size_t(n), sm) && sm.status == 1) {
                        log("netplay: relay refused join room '%s' (full)", room.c_str());
                        return false;
                    }
                }
            }
        } else {
            plat::sleep_ns(5'000'000);
        }
    }
    log("netplay: relay pairing timed out (no host in room '%s')", room.c_str());
    return false;
}

// ---- input provider / boundary hook ---------------------------------------------------------------------------

bool same_pad(const plat::PadState& a, const plat::PadState& b) {
    return a.buttons == b.buttons && a.lx == b.lx && a.ly == b.ly && a.rx == b.rx && a.ry == b.ry;
}

void invalidate_from(uint64_t k) {
    for (auto it = g_step_cached.begin(); it != g_step_cached.end();)
        if (it->first >= k) it = g_step_cached.erase(it);
        else ++it;
    for (auto it = g_used_remote.begin(); it != g_used_remote.end();)
        if (it->first >= k) it = g_used_remote.erase(it);
        else ++it;
    for (auto it = g_used_valid.begin(); it != g_used_valid.end();)
        if (*it >= k) it = g_used_valid.erase(it);
        else ++it;
}

plat::PadState input_provider(int player, uint64_t frame) {
    if (!g_active.load(std::memory_order_relaxed)) return {};
    const bool local = player == g_my_player.load(std::memory_order_relaxed);
    if (!g_battle_mode) {
        const uint64_t d = uint64_t(g_menu_delay.load(std::memory_order_relaxed));
        if (frame < d) return {};
        const uint64_t src = frame - d;
        if (src == 0) return {};  // sample 0 is neutral by definition
        if (local) {
            auto it = g_local.find(src);
            return it != g_local.end() ? it->second : plat::PadState{};
        }
        auto it = g_remote_real.find(src);
        return it != g_remote_real.end() ? it->second : plat::PadState{};
    }
    if (local) {
        auto it = g_local.find(frame);
        return it != g_local.end() ? it->second : plat::PadState{};
    }
    auto cit = g_step_cached.find(frame);
    if (cit != g_step_cached.end()) return cit->second;
    plat::PadState p{};
    auto exact = g_remote_real.find(frame);
    if (exact != g_remote_real.end()) {
        p = exact->second;
    } else {
        auto ub = g_remote_real.lower_bound(frame);
        if (ub != g_remote_real.begin()) {
            --ub;
            p = ub->second;
        }
    }
    g_step_cached[frame] = p;
    g_used_remote[frame] = p;
    g_used_valid.insert(frame);
    return p;
}

void drain_inbox() {
    std::vector<RemoteSample> samples;
    std::vector<RemoteHash> hashes;
    {
        std::lock_guard lk(g_inbox_m);
        samples.swap(g_inbox_samples);
        hashes.swap(g_inbox_hashes);
    }
    for (const RemoteSample& s : samples) {
        g_remote_real[uint64_t(s.frame)] = s.p;
        if (!g_remote_frame_valid || uint64_t(s.frame) > g_last_remote_frame) {
            g_last_remote_frame = s.frame;
            g_remote_frame_valid = true;
        }
    }
    for (const RemoteHash& h : hashes) g_peer_hashes[uint64_t(h.frame)] = h.hash;
}

int16_t clamp_axis(int32_t v) {
    return int16_t(std::clamp(v, -int32_t(plat::kStickMax), int32_t(plat::kStickMax)));
}

void send_input(uint64_t frame, const plat::PadState& p) {
    if (!g_active.load(std::memory_order_relaxed) || g_session_over.load(std::memory_order_relaxed)) return;
    InputMsg im{};
    im.hdr.magic = kMagic;
    im.hdr.type = kMsgInput;
    im.hdr.seq = g_local_seq.fetch_add(1, std::memory_order_relaxed);
    im.hdr.frame = uint32_t(frame);
    im.buttons = p.buttons;
    im.lx = p.lx;
    im.ly = p.ly;
    im.rx = p.rx;
    im.ry = p.ry;
    std::vector<std::pair<uint64_t, plat::PadState>> tail;
    auto it = g_local.upper_bound(frame);
    while (it != g_local.begin() && tail.size() < kInputHistory) {
        --it;
        tail.push_back(*it);
    }
    std::reverse(tail.begin(), tail.end());
    im.count = uint8_t(tail.size());
    for (size_t k = 0; k < tail.size(); k++) {
        InputSample& s = im.hist[k];
        s.frame = uint32_t(tail[k].first);
        s.buttons = tail[k].second.buttons;
        s.lx = clamp_axis(tail[k].second.lx);
        s.ly = clamp_axis(tail[k].second.ly);
        s.rx = clamp_axis(tail[k].second.rx);
        s.ry = clamp_axis(tail[k].second.ry);
    }
    send_peer(&im, sizeof im);
}

void send_state_hash(uint64_t frame, uint64_t hash) {
    if (!g_active.load(std::memory_order_relaxed) || g_session_over.load(std::memory_order_relaxed)) return;
    StateHashMsg sh{};
    sh.hdr.magic = kMagic;
    sh.hdr.type = kMsgStateHash;
    sh.hdr.seq = g_local_seq.fetch_add(1, std::memory_order_relaxed);
    sh.hdr.frame = uint32_t(frame);
    sh.hash = hash;
    send_peer(&sh, sizeof sh);
}

void prune_maps(uint64_t current) {
    uint64_t cut = current > 128 ? current - 128 : 0;
    for (auto it = g_local.begin(); it != g_local.end();)
        if (it->first < cut) it = g_local.erase(it);
        else ++it;
    for (auto it = g_remote_real.begin(); it != g_remote_real.end();)
        if (it->first < cut) it = g_remote_real.erase(it);
        else ++it;
    for (auto it = g_hashes.begin(); it != g_hashes.end();)
        if (it->first + 512 < current) it = g_hashes.erase(it);
        else ++it;
}

void check_peer_hashes(uint64_t F) {
    for (auto it = g_peer_hashes.begin(); it != g_peer_hashes.end();) {
        uint64_t hf = it->first;
        if (hf + kHashDelay > F) {
            ++it;
            continue;
        }
        auto lit = g_hashes.find(hf);
        if (lit == g_hashes.end()) {
            ++it;
            continue;
        }
        uint64_t local = lit->second, peer = it->second;
        if (local && peer) {
            if (local == peer) {
                g_hash_ok++;
            } else {
                if (g_desync == 0 || g_verbose)
                    log("netplay: DESYNC at frame %llu: local %016llx != peer %016llx (rollbacks %llu)",
                        (unsigned long long)hf, (unsigned long long)local, (unsigned long long)peer,
                        (unsigned long long)g_rollbacks);
                g_desync++;
            }
        }
        it = g_peer_hashes.erase(it);
    }
}

void boundary_hook(CPU&, uint64_t F) {
    if (!g_active.load(std::memory_order_relaxed)) return;
    if (g_session_over.load(std::memory_order_relaxed) || g_net_stop.load(std::memory_order_relaxed)) {
        finish_session("peer disconnected");
        return;
    }
    const uint64_t last_packet = g_last_packet_ns.load(std::memory_order_relaxed);
    if (last_packet && plat::monotonic_ns() - last_packet > 5'000'000'000ull) {
        finish_session("peer silent for 5 s");
        return;
    }
    drain_inbox();

    // Capture this peer's local sample for frame F once, and send it with redundant history.
    if (!g_local.count(F)) {
        plat::PadState p = hid::read_local_slot(g_local_slot.load(std::memory_order_relaxed), F);
        g_local[F] = p;
        send_input(F, p);
    }

    const bool tracking = rollback::tracking_active();
    if (!tracking && g_battle_mode) {
        g_battle_mode = false;
        g_in_battle.store(false, std::memory_order_relaxed);
        g_battle_start_frame = 0;
        g_step_cached.clear();
        g_used_remote.clear();
        g_used_valid.clear();
        g_hashes.clear();
        g_peer_hashes.clear();
        log("netplay: battle ended at frame %llu (menu lockstep)", (unsigned long long)F);
    }
    if (!g_battle_mode && tracking) {
        g_battle_mode = true;
        g_in_battle.store(true, std::memory_order_relaxed);
        g_battle_start_frame = F;
        g_step_cached.clear();
        g_used_remote.clear();
        g_used_valid.clear();
        g_hashes.clear();
        g_peer_hashes.clear();
        log("netplay: battle sync begins at frame %llu (rollback window online)", (unsigned long long)F);
    }

    if (!tracking || !g_battle_mode) {
        g_rollback_frames.store(0, std::memory_order_relaxed);
        // Menus: lockstep with a fixed input delay; wait for the remote sample needed by step F.
        const uint64_t d = uint64_t(g_menu_delay.load(std::memory_order_relaxed));
        if (F > d) {
            const uint64_t need = F - d;
            uint64_t t0 = plat::monotonic_ns();
            while (!g_remote_real.count(need)) {
                if (g_session_over.load(std::memory_order_relaxed) || g_net_stop.load(std::memory_order_relaxed)) return;
                if (plat::monotonic_ns() - t0 > kMenuAlignWaitNs) {
                    if (!g_logged_wait)
                        log("netplay: waited >100 ms for remote input frame %llu (at frame %llu)", (unsigned long long)need,
                            (unsigned long long)F),
                            g_logged_wait = true;
                    break;
                }
                plat::sleep_ns(200'000);
                drain_inbox();
            }
        }
        if ((F & 127) == 0) prune_maps(F);
        if (g_verbose && F % 300 == 0)
            log("netplay: menu frame %llu (local %zu, remote %zu)", (unsigned long long)F, g_local.size(),
                g_remote_real.size());
        return;
    }

    if (!rollback::in_replay()) {
        static const int max_lead = [] {
            const char* e = std::getenv("NX_NET_MAX_LEAD");
            return e ? std::atoi(e) : 12;  // at most 12 predicted frames, like the PC rollback cap
        }();
        if (max_lead > 0 && g_remote_frame_valid) {
            uint64_t t0 = plat::monotonic_ns();
            while (g_last_remote_frame + uint64_t(max_lead) < F) {
                if (g_session_over.load(std::memory_order_relaxed) || g_net_stop.load(std::memory_order_relaxed)) return;
                if (plat::monotonic_ns() - t0 > 500'000'000ull) break;
                plat::sleep_ns(150'000);
                drain_inbox();
            }
        }
    }

    // Frames the game is running ahead of the newest remote input: how many frames a contradictory input
    // arriving now would roll back. This is the "ROLLBACK" number on the PC overlay.
    if (!rollback::in_replay()) {
        int pending = 0;
        if (g_remote_frame_valid && F > g_last_remote_frame)
            pending = int(std::min<uint64_t>(F - g_last_remote_frame, 12));
        g_rollback_frames.store(pending, std::memory_order_relaxed);
    }

    uint64_t h = state_hash();
    if (h) g_hashes[F] = h;

    if (g_verbose && rollback::in_replay())
        log("netplay: replay boundary %llu -> %llu hash %016llx", (unsigned long long)F,
            (unsigned long long)rollback::replay_until(), (unsigned long long)h);

    if (!rollback::in_replay()) {
        if (F >= kHashDelay) {
            uint64_t hf = F - kHashDelay;
            if (hf >= g_battle_start_frame) {
                auto it = g_hashes.find(hf);
                if (it != g_hashes.end() && it->second) send_state_hash(hf, it->second);
            }
        }
        check_peer_hashes(F);
        if ((F & 127) == 0) prune_maps(F);
        const uint64_t base = rollback::oldest_frame();
        uint64_t earliest = 0;
        bool found = false;
        for (uint64_t k : g_used_valid) {
            if (k >= F) continue;
            auto rit = g_remote_real.find(k);
            if (rit == g_remote_real.end()) continue;
            auto uit = g_used_remote.find(k);
            if (uit == g_used_remote.end()) continue;
            if (!same_pad(uit->second, rit->second)) {
                if (k < base) {
                    if (g_overdue_logged != k + 1) {
                        log("netplay: input for frame %llu arrived too late (window starts at %llu) — overdue",
                            (unsigned long long)k, (unsigned long long)base);
                        g_overdue_logged = k + 1;
                        g_desync++;
                    }
                    continue;
                }
                if (!found || k < earliest) earliest = k, found = true;
            }
        }
        if (found) {
            const uint64_t n = g_rollbacks + 1;
            if (g_verbose || n <= 3 || (n % 30 == 0))
                log("netplay: rollback #%llu to frame %llu (at frame %llu)", (unsigned long long)n,
                    (unsigned long long)earliest, (unsigned long long)F);
            invalidate_from(earliest);
            g_rollbacks = n;
            if (!rollback::request_rollback(earliest, F)) {
                log("netplay: rollback to frame %llu failed (window reset); session states may diverge",
                    (unsigned long long)earliest);
                g_desync++;
                return;
            }
            return;
        }
    }
    if (g_verbose && (F % 300 == 0))
        log("netplay: frame %llu rollbacks %llu hashes_ok %llu desync %llu rtt %.1f ms", (unsigned long long)F,
            (unsigned long long)g_rollbacks, (unsigned long long)g_hash_ok, (unsigned long long)g_desync,
            double(g_rtt_ns.load()) / 1e6);
}

// ---- network thread -------------------------------------------------------------------------------------------

void on_packet(const char* buf, int n, const sockaddr_storage& from) {
    MsgHdr hdr;
    if (!msg_decode_hdr(buf, size_t(n), hdr)) return;
    {
        std::lock_guard lk(g_sock_mtx);
        if (g_peer_addr_len == 0 || !same_addr(from, g_peer_addr)) return;
    }
    if (hdr.type == kMsgInput) {
        InputMsg im;
        if (!msg_decode(buf, size_t(n), im)) return;
        std::lock_guard lk(g_inbox_m);
        auto add = [&](uint32_t frame, uint64_t buttons, int32_t lx, int32_t ly, int32_t rx, int32_t ry) {
            plat::PadState p{};
            p.buttons = buttons;
            p.lx = lx;
            p.ly = ly;
            p.rx = rx;
            p.ry = ry;
            g_inbox_samples.push_back({frame, p});
        };
        add(hdr.frame, im.buttons, im.lx, im.ly, im.rx, im.ry);
        int cnt = std::min<int>(im.count, kInputHistory);
        for (int k = 0; k < cnt; k++) {
            const InputSample& s = im.hist[k];
            add(s.frame, s.buttons, s.lx, s.ly, s.rx, s.ry);
        }
        g_last_packet_ns.store(plat::monotonic_ns(), std::memory_order_relaxed);
    } else if (hdr.type == kMsgStateHash) {
        StateHashMsg sh;
        if (!msg_decode(buf, size_t(n), sh)) return;
        std::lock_guard lk(g_inbox_m);
        g_inbox_hashes.push_back({hdr.frame, sh.hash});
        g_last_packet_ns.store(plat::monotonic_ns(), std::memory_order_relaxed);
    } else if (hdr.type == kMsgPing) {
        PingMsg pm;
        if (!msg_decode(buf, size_t(n), pm)) return;
        PongMsg po{};
        po.hdr.magic = kMagic;
        po.hdr.type = kMsgPong;
        po.hdr.seq = g_local_seq.fetch_add(1, std::memory_order_relaxed);
        po.hdr.frame = pm.hdr.frame;
        po.t_ns = pm.t_ns;
        send_peer(&po, sizeof po);
        g_last_packet_ns.store(plat::monotonic_ns(), std::memory_order_relaxed);
    } else if (hdr.type == kMsgPong) {
        PongMsg pm;
        if (!msg_decode(buf, size_t(n), pm)) return;
        uint64_t now = plat::monotonic_ns();
        if (pm.t_ns && pm.t_ns <= now) {
            uint64_t rtt = now - pm.t_ns;
            uint64_t prev = g_rtt_ns.load();
            g_rtt_ns.store(prev ? prev / 4 * 3 + rtt / 4 : rtt, std::memory_order_relaxed);
        }
        g_last_packet_ns.store(now, std::memory_order_relaxed);
    } else if (hdr.type == kMsgSaveHash) {
        SaveHashMsg sh;
        if (!msg_decode(buf, size_t(n), sh)) return;
        g_peer_save_hash.store(sh.hash, std::memory_order_relaxed);
        g_last_packet_ns.store(plat::monotonic_ns(), std::memory_order_relaxed);
        if (!g_save_hash_logged) {
            uint64_t mine = g_my_save_hash.load(std::memory_order_relaxed);
            if (mine && sh.hash) {
                g_save_hash_logged = true;
                if (mine == sh.hash)
                    log("netplay: save data hash matches (%016llx)", (unsigned long long)mine);
                else
                    log("netplay: AVISO: los guardados difieren (local %016llx, peer %016llx); los menús pueden no "
                        "coincidir", (unsigned long long)mine, (unsigned long long)sh.hash);
            }
        }
    } else if (hdr.type == kMsgDisconnect) {
        g_session_over.store(true);
        g_net_stop.store(true);
    }
}

void net_thread_main() {
    char buf[2048];
    uint64_t last_ping = 0, last_save_hash = 0;
    while (!g_net_stop.load(std::memory_order_relaxed)) {
        int processed = 0;
        while (processed < 64) {
            sockaddr_storage from{};
            socklen_t from_len = 0;
            int n = recv_nowait(buf, sizeof buf, &from, &from_len);
            if (n <= 0) break;
            on_packet(buf, n, from);
            processed++;
        }
        uint64_t now = plat::monotonic_ns();
        if (now - last_save_hash > 1'000'000'000ull && g_my_save_hash.load(std::memory_order_relaxed) != 0 &&
            g_peer_save_hash.load(std::memory_order_relaxed) == 0) {
            last_save_hash = now;
            send_save_hash();
        }
        if (now - last_ping > 500'000'000ull) {
            last_ping = now;
            PingMsg pm{};
            pm.hdr.magic = kMagic;
            pm.hdr.type = kMsgPing;
            pm.hdr.seq = g_local_seq.fetch_add(1, std::memory_order_relaxed);
            pm.hdr.frame = uint32_t(g_frame.load(std::memory_order_relaxed));
            pm.t_ns = now;
            send_peer(&pm, sizeof pm);
        }
        if (!processed) plat::sleep_ns(300'000);
    }
}

bool host_handshake(uint16_t port, bool use_relay, const sockaddr_storage& relay, socklen_t relay_len,
                    const std::string& room, uint64_t& seed) {
    if (use_relay) {
        if (!bind_sockets(0)) return false;
        if (!relay_register_host(relay, relay_len, room)) return false;
    } else {
        if (!bind_sockets(port)) return false;
    }
    log("netplay: hosting%s on port %u, waiting for client...", use_relay ? " through relay" : "", port);
    char buf[2048];
    uint64_t deadline = plat::monotonic_ns() + 60'000'000'000ull;
    while (plat::monotonic_ns() < deadline) {
        sockaddr_storage from{};
        socklen_t from_len = 0;
        int n = recv_nowait(buf, sizeof buf, &from, &from_len);
        if (n <= 0) {
            plat::sleep_ns(1'000'000);
            continue;
        }
        MsgHdr hdr;
        if (!msg_decode_hdr(buf, size_t(n), hdr) || hdr.type != kMsgJoin) continue;
        JoinMsg jm;
        if (!msg_decode(buf, size_t(n), jm)) continue;
        if (use_relay) {
            if (!same_addr(from, relay)) continue;
            std::lock_guard lk(g_sock_mtx);
            g_peer_addr = relay;
            g_peer_addr_len = relay_len;
        } else {
            std::lock_guard lk(g_sock_mtx);
            g_peer_addr = from;
            g_peer_addr_len = from_len;
        }
        log("netplay: join from %s", addr_str(from, from_len).c_str());
        AcceptMsg am{};
        am.hdr.magic = kMagic;
        am.hdr.type = kMsgAccept;
        am.hdr.seq = g_local_seq.fetch_add(1);
        am.hdr.frame = 0;
        am.seed = seed;
        am.player_id = 1;
        for (int k = 0; k < 3; k++) {
            send_peer(&am, sizeof am);
            plat::sleep_ns(5'000'000);
        }
        plat::sleep_ns(kStartAlignNs);
        return true;
    }
    log("netplay: timed out waiting for a client");
    return false;
}

bool client_handshake(const char* join_env, uint16_t port, bool use_relay, const sockaddr_storage& relay,
                      socklen_t relay_len, const std::string& room, uint64_t& seed) {
    if (!bind_sockets(0)) return false;
    if (use_relay) {
        if (!relay_register_client(relay, relay_len, room)) return false;
    } else {
        sockaddr_storage host{};
        socklen_t host_len = 0;
        if (!resolve_endpoint(join_env, port, host, host_len)) {
            log("netplay: invalid NX_NET_JOIN '%s'", join_env);
            return false;
        }
        std::lock_guard lk(g_sock_mtx);
        g_peer_addr = host;
        g_peer_addr_len = host_len;
    }
    uint64_t t_first = plat::monotonic_ns(), last_send = 0;
    JoinMsg jm{};
    jm.hdr.magic = kMagic;
    jm.hdr.type = kMsgJoin;
    jm.hdr.seq = g_local_seq.fetch_add(1);
    jm.hdr.frame = 0;
    jm.seed = gen_seed();
    std::snprintf(jm.name, sizeof jm.name, "Player2");
    char buf[2048];
    while (plat::monotonic_ns() - t_first < 15'000'000'000ull) {
        uint64_t now = plat::monotonic_ns();
        if (now - last_send >= 300'000'000ull) {
            last_send = now;
            send_peer(&jm, sizeof jm);
        }
        sockaddr_storage from{};
        socklen_t from_len = 0;
        int n = recv_nowait(buf, sizeof buf, &from, &from_len);
        if (n > 0) {
            MsgHdr hdr;
            if (!msg_decode_hdr(buf, size_t(n), hdr) || hdr.type != kMsgAccept) continue;
            AcceptMsg am;
            if (!msg_decode(buf, size_t(n), am)) continue;
            {
                std::lock_guard lk(g_sock_mtx);
                if (g_peer_addr_len == 0 || !same_addr(from, g_peer_addr)) continue;
            }
            seed = am.seed;
            uint64_t t_accept = plat::monotonic_ns();
            uint64_t half = (t_accept - t_first) / 2;
            uint64_t wait = kStartAlignNs > half ? kStartAlignNs - half : 0;
            log("netplay: accepted by %s (seed %llu, rtt ~ %.1f ms)", addr_str(from, from_len).c_str(),
                (unsigned long long)seed, double(t_accept - t_first) / 1e6);
            plat::sleep_ns(wait);
            return true;
        }
        plat::sleep_ns(1'000'000);
    }
    log("netplay: timed out waiting for host accept");
    return false;
}

}  // namespace

// ---- public API -----------------------------------------------------------------------------------------------

void start() {
    static const char* host_env = std::getenv("NX_NET_HOST");
    static const char* join_env = std::getenv("NX_NET_JOIN");
    if ((!host_env || !*host_env) && (!join_env || !*join_env)) return;  // offline
    if (!sock_init() || !create_sockets()) {
        log("netplay: socket setup failed");
        close_sockets();
        return;
    }
    g_verbose = std::getenv("NX_NET_VERBOSE") != nullptr;
    const bool host = host_env && host_env[0] == '1';
    g_host = host ? 1 : 0;
    uint16_t port = 27015;
    if (const char* pe = std::getenv("NX_NET_PORT")) {
        int v = std::atoi(pe);
        if (v > 0 && v < 65536) port = uint16_t(v);
    }
    if (const char* de = std::getenv("NX_NET_DELAY")) {
        int v = std::atoi(de);
        if (v >= 1) g_menu_delay = std::clamp(v, 1, 10);
    }
    if (const char* se = std::getenv("NX_NET_LOCAL_PAD")) {
        int v = std::atoi(se);
        if (v == 0 || v == 1) g_local_slot = v;
    }
    const char* relay_env = std::getenv("NX_NET_RELAY");
    const char* room_env = std::getenv("NX_NET_ROOM");
    const std::string room = (room_env && *room_env) ? room_env : "default";
    const bool use_relay = relay_env && *relay_env;
    sockaddr_storage relay{};
    socklen_t relay_len = 0;
    if (use_relay && !parse_ip_port(relay_env, relay, relay_len)) {
        log("netplay: invalid NX_NET_RELAY '%s' (want ip:port)", relay_env);
        close_sockets();
        return;
    }
    uint64_t seed = host ? gen_seed() : 0;
    bool ok = host ? host_handshake(port, use_relay, relay, relay_len, room, seed)
                   : client_handshake(join_env, port, use_relay, relay, relay_len, room, seed);
    if (!ok) {
        close_sockets();
        return;
    }
    g_my_player = host ? 0 : 1;
    g_session_seed = seed;
    g_session_over = false;
    g_net_stop = false;
    g_rollback_frames.store(0, std::memory_order_relaxed);
    g_in_battle.store(false, std::memory_order_relaxed);
    g_end_logged = false;
    g_save_hash_logged = false;
    g_peer_save_hash = 0;
    g_my_save_hash = compute_save_hash();
    g_last_packet_ns.store(plat::monotonic_ns(), std::memory_order_relaxed);
    g_active = true;
    if (!g_provider_set) {
        hid::set_input_provider(input_provider);
        g_provider_set = true;
    }
    rollback::set_boundary_hook(boundary_hook);
    rollback::set_enabled(true);
    det::start_session(seed);
    std::thread(net_thread_main).detach();
    if (g_my_save_hash.load(std::memory_order_relaxed) != 0) send_save_hash();
    log("netplay: session active as %s (seed %llu, menu delay %d, local pad %d)", host ? "host/P1" : "client/P2",
        (unsigned long long)seed, g_menu_delay.load(), g_local_slot.load());
}

bool active() { return g_active.load(); }
bool session_over() { return g_session_over.load(); }
bool in_battle() { return g_active.load(std::memory_order_relaxed) && g_in_battle.load(std::memory_order_relaxed); }
uint64_t rtt_ns() { return g_rtt_ns.load(); }
int rollback_frames() { return g_rollback_frames.load(); }
void abort_session() {
    if (!g_active.load()) return;
    MsgHdr h{};
    h.magic = kMagic;
    h.type = kMsgDisconnect;
    h.seq = g_local_seq.fetch_add(1, std::memory_order_relaxed);
    send_peer(&h, sizeof h);
    finish_session("aborted");
}

}  // namespace nx::netplay
