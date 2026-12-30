// Network HLE: the Switch's nn::socket / nn::nifm / nn::nsd implemented over real host sockets, so the game's OWN
// online menu can make genuine network calls instead of being told "no network" at every step.
//
// The game's online is nn::nex (statically linked in main: JobNNIDLogin/JobSigloLogin, RendezVous, PRUDPStream,
// StationProbe, RVNATRelay, HttpClient over a bundled curl). It talks through the OLD POSIX-style nn::socket
// overloads — Connect(int, sockaddr const*, uint), GetAddrInfo(char const*, char const*, addrinfo const*,
// addrinfo**), Poll(pollfd*, int, int), InetPton/InetNtop/InetAton — which use the standard BSD structs (no layout
// guessing needed, unlike the newer SockAddr/AddrInfo ones). All of them are registered below, together with the
// typed-enum overloads the sdk itself may call.
//
// The official nex backends are gone. NX_NET_DNS ("host1=ip,host2=ip", "*.suffix=ip") aims nsd::Resolve and
// GetAddrInfo at a server you control — that is how the private server (docs/online-privado.md) takes over the
// whole flow. Every send/recv is dumped (hex + ASCII, rate-limited; NX_NET_DUMP=0 disables) so the wire protocol
// can be read off the log next to what tools/online_probe.py captures server-side.
//
// WHY THIS FILE IS DIFFERENT FROM A NORMAL HLE MODULE
// ---------------------------------------------------
// The Switch SDK headers are not in this repository (they are under NDA), so the exact memory layout of the SDK's
// structs (nn::socket::SockAddr, nn::socket::AddrInfo, nn::nsd::Fqdn, ...) is NOT known for certain. The layouts
// below are a best-effort reading of the SDK. To turn those guesses into facts, every struct the game hands us is
// DUMPED to the log as raw hex (log_hex), together with the length argument, so the real layout can be read off the
// log and the interpretations corrected. Nothing is dereferenced without first checking the pointer is mapped
// (vm_query), so a wrong guess shows up in the log instead of crashing the game.
//
// The goal of this first cut is to let the game's online menu get as far as it can and to RECORD everything it does:
// which services it calls, with what arguments, to which address. From that log the next iteration is decided.
#ifdef _WIN32
#include "win_sock_compat.h"
#endif
#include <nx/cpu.h>
#include <nx/runtime.h>

#include "audio_control.h"
#include "custom_ost_net.h"
#include "netplay/red.h"
#include "netplay/rewind.h"
#include "kernel.h"  // KEvent/EventState/handle_add: the pre-signaled event for the account flow below
#include "net_bridge.h"

#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <atomic>
#include <cctype>
#if !defined(_WIN32)
#include <dlfcn.h>
#include <sys/mman.h>
#endif
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <thread>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

namespace nx {

namespace {

// ---- logging ---------------------------------------------------------------------------------------------
// Inside an HLE function this is the mangled-ish name it was registered for; handy to tell calls apart.
const char* who() {
    const char* n = hle_current_name();
    return n ? n : "?";
}

// Dump the first `n` (<=64) bytes at a guest pointer as hex, so the real SDK struct layout can be read off the log.
// Validates the pointer first: an unmapped pointer is reported, never dereferenced.
void log_hex(const char* tag, uint64_t ptr, uint64_t n) {
    if (!ptr) {
        log("net %s [%s]: null pointer", who(), tag);
        return;
    }
    VmInfo v = vm_query(ptr);
    if (v.state == kMemFree) {
        log("net %s [%s]: ptr %llx is NOT mapped (state %#x) — refusing to read it", who(), tag,
            (unsigned long long)ptr, v.state);
        return;
    }
    if (n > 64) n = 64;
    char hex[64 * 3 + 1];
    int o = 0;
    for (uint64_t i = 0; i < n; i++) o += std::snprintf(hex + o, sizeof hex - o, "%02x ", ld<uint8_t>(ptr + i));
    log("net %s [%s]: %llu bytes @%llx: %s", who(), tag, (unsigned long long)n, (unsigned long long)ptr, hex);
}

// A human-readable sockaddr_in for logs.
std::string addr_str(const sockaddr_in& a) {
    char buf[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a.sin_addr, buf, sizeof buf);
    return std::string(buf) + ":" + std::to_string(ntohs(a.sin_port));
}

// ---- the guest<->host socket table ------------------------------------------------------------------------
// The game gets a descriptor from nn::socket::Socket and passes it back to every other call. We hand out our own
// small descriptors and map them to real host sockets, so host fd numbers never leak into the guest.
std::mutex g_mtx;
std::map<int, int> g_fd_map;  // guest descriptor -> host fd
int g_next_fd = 64;           // start high: guest descriptors below this are not ours

// Per-descriptor metadata for the custom OST P2P side channel: only UDP datagram sockets, with the last connected
// peer endpoint. Protected by g_mtx.
struct GuestSock {
    bool dgram = false;
    bool connected = false;
    uint32_t peer_ip = 0;  // network byte order
    uint16_t peer_port = 0;
};
std::map<int, GuestSock> g_sock_info;
std::mutex g_send_mtx;  // serializes the OST worker's sends with socket close (never held across a blocking recv)

int host_fd(int guest_fd) {
    std::lock_guard lk(g_mtx);
    auto it = g_fd_map.find(guest_fd);
    return it == g_fd_map.end() ? -1 : it->second;
}

bool sock_info(int gfd, GuestSock& out) {
    std::lock_guard lk(g_mtx);
    auto it = g_sock_info.find(gfd);
    if (it == g_sock_info.end()) return false;
    out = it->second;
    return true;
}

// Per-thread last error, the way errno works (nn::socket::GetLastError reads it).
thread_local int t_last_error = 0;
void set_last_error(int e) { t_last_error = e ? e : 1; }  // never 0 (0 would mean "no error")

// Set a 32-bit return the way the SDK does (sign-extended into x0, as the stubs did).
void ret_i32(CPU& c, int32_t v) { c.x[0] = uint64_t(int64_t(v)); }
void ret_u32(CPU& c, uint32_t v) { c.x[0] = uint64_t(v); }
void ret_bool(CPU& c, bool v) { c.x[0] = v ? 1 : 0; }

// ---- nn::socket::SockAddr (BEST GUESS — verify against the log_hex dumps) ---------------------------------
// Reading of the SDK's SockAddr. Current guess: u32 family @0, u16 port @4 (network byte order), u32 IPv4 @8.
// Every SockAddr the game passes is hex-dumped by the callers, so if the real layout differs the dump shows it and
// this function is a two-line fix.
bool guest_to_sockaddr(uint64_t g, sockaddr_in& out) {
    if (!g) return false;
    VmInfo v = vm_query(g);
    if (v.state == kMemFree) return false;
    const uint32_t family = ld<uint32_t>(g);       // @0
    const uint16_t port_net = ld<uint16_t>(g + 4);  // @4
    const uint32_t ipv4 = ld<uint32_t>(g + 8);      // @8
    std::memset(&out, 0, sizeof out);
    out.sin_family = AF_INET;  // the online menu is IPv4 in practice; IPv6 handled once the layout is confirmed
    out.sin_port = port_net;
    std::memcpy(&out.sin_addr, &ipv4, 4);
    log("net %s: SockAddr guess family=%u port=%u addr=%s", who(), family, (unsigned)ntohs(port_net), addr_str(out).c_str());
    return true;
}

// Write a host sockaddr_in back into a guest SockAddr (Accept, GetSockName, ...). Mirror of the guess above.
void host_to_guest_sockaddr(const sockaddr_in& in, uint64_t g) {
    if (!g) return;
    VmInfo v = vm_query(g);
    if (v.state == kMemFree) return;
    st<uint32_t>(g, 2);                 // family = AF_INET (guess)
    st<uint16_t>(g + 4, in.sin_port);   // port, network byte order
    uint32_t ipv4;
    std::memcpy(&ipv4, &in.sin_addr, 4);
    st<uint32_t>(g + 8, ipv4);
}

// ---- the POSIX-style sockaddr (what P4AU's nn::nex actually passes) -----------------------------------------------
// The game's online library imports the old overloads — Connect(int, sockaddr const*, uint), Accept(int, sockaddr*,
// uint*), GetSockName(int, sockaddr*, uint*), RecvFrom/SendTo — which take the standard BSD struct: sa_family u16
// @0 (AF_INET=2), sin_port u16 @2 in network byte order, sin_addr u32 @4. Same layout on the guest sdk (musl) and
// the host, so unlike the SockAddr guess above this needs no correction pass.

bool guest_to_sockaddr_posix(uint64_t g, sockaddr_in& out) {
    if (!g) return false;
    VmInfo v = vm_query(g);
    if (v.state == kMemFree) return false;
    std::memset(&out, 0, sizeof out);
    out.sin_family = AF_INET;  // the online menu is IPv4 in practice; IPv6 handled once the layout is confirmed
    out.sin_port = ld<uint16_t>(g + 2);
    uint32_t ipv4 = ld<uint32_t>(g + 4);
    std::memcpy(&out.sin_addr, &ipv4, 4);
    return true;
}

void host_to_guest_sockaddr_posix(const sockaddr_in& in, uint64_t g) {
    if (!g) return;
    VmInfo v = vm_query(g);
    if (v.state == kMemFree) return;
    // The guest's POSIX sockaddr is the BSD layout (confirmed by Connect's dump: 00 02 20 fb 7f 00 00 01 =
    // sin_len, sin_family=AF_INET at byte 1, sin_port network order, sin_addr). Writing AF_INET as a u16 at
    // offset 0 put the family in sin_len and left sin_family=0.
    st<uint8_t>(g, 16);                // sin_len = sizeof(struct sockaddr_in)
    st<uint8_t>(g + 1, 2);             // sin_family = AF_INET
    st<uint16_t>(g + 2, in.sin_port);  // network byte order
    st<uint32_t>(g + 4, in.sin_addr.s_addr);
}

// The sdk's msg flags are the BSD numbers; two of them collide with different Linux meanings:
// MSG_WAITALL is 0x40 on BSD but 0x100 on Linux, MSG_DONTWAIT is 0x80 on BSD but 0x40 on Linux. Bits
// 0x1..0x20 (OOB/PEEK/DONTROUTE/CTRUNC/PROXY/TRUNC) agree. Translate the two colliding bits.
int host_msgflag(int f) {
    int r = f & 0x3F;
    if (f & 0x040) r |= MSG_WAITALL;
    if (f & 0x080) r |= MSG_DONTWAIT;
    return r | (f & ~0xFF);  // higher bits (NOSIGNAL & co.) pass through; the log shows them if they appear
}

// Map the guest Family/Type/Protocol enums to host values. The enum numbers are a guess (BSD-ish: AF_INET=2,
// SOCK_STREAM=1, SOCK_DGRAM=2, IPPROTO_TCP=6, IPPROTO_UDP=17); the raw values are logged so they can be corrected.
int host_family(int family) {
    switch (family) {
        case 2: return AF_INET;   // AF_INET (guess)
        case 10: return AF_INET6;  // AF_INET6 (guess) — not really supported yet
        case 0: return AF_INET;   // AF_UNSPEC: default to IPv4
        default: return AF_INET;
    }
}
int host_type(int type) {
    switch (type) {
        case 1: return SOCK_STREAM;  // SOCK_STREAM (guess)
        case 2: return SOCK_DGRAM;   // SOCK_DGRAM (guess)
        default: return type;
    }
}

}  // namespace

// ---- nn::nifm: the game asks "is there a network?" — from now on, yes -----------------------------------------------------------------
// A submitted network request is "on hold" (being processed) for a short window, as on real hardware: the game
// submits it, polls IsNetworkRequestOnHold until it clears, then proceeds. Returning "not on hold" the instant the
// request is submitted made the game conclude the network never came up (it went straight to the error applet).
std::atomic<int64_t> g_net_req_until_ns{0};
int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void nifm_ok(CPU& c) {
    log("net %s: -> ok", who());  // Initialize / Cancel / socket::Initialize
    ret_u32(c, 0);
}
void nifm_submit_request(CPU& c) {
    // SubmitNetworkRequest / SubmitNetworkRequestAndWait: the request is now being processed.
    g_net_req_until_ns.store(now_ns() + 250'000'000);  // "on hold" for a quarter of a second
    // caller = guest link register: which game function is driving the online flow (to disassemble it later).
    log("net %s: SubmitNetworkRequest -> ok (request on hold), caller %s", who(), describe(c.x[30]).c_str());
    ret_u32(c, 0);
}
void nifm_is_network_available(CPU& c) {
    log("net %s: IsNetworkAvailable -> TRUE, caller %s", who(), describe(c.x[30]).c_str());  // THE gate: the online menu checks this first
    ret_bool(c, true);
}
void nifm_request_on_hold(CPU& c) {
    const bool on_hold = now_ns() < g_net_req_until_ns.load();
    static int n = 0;
    if (n < 40 || (n++ & 0x3F) == 0)
        log("net %s: IsNetworkRequestOnHold -> %s (call %d)", who(), on_hold ? "true" : "false", n);
    ret_bool(c, on_hold);
}
void nifm_error_result(CPU& c) {
    log("net %s: HandleNetworkRequestErrorResult -> ok", who());
    ret_u32(c, 0);
}
void nifm_proxy_setting(CPU& c) {
    log("net %s: GetCurrentProxySetting -> no proxy", who());
    ret_u32(c, 0);
}
// The game asks the system for its own IP before going online. The real SDK calls the nifm sysmodule over IPC and
// there is no nifm service here, so the call fails and the game ends up in the error path (ShowError -> applet ->
// crash). Answer with the host's primary IPv4 — the address the host itself would use to reach the network — so the
// online flow can proceed. in_addr is 4 bytes in network byte order, same as sockaddr_in::sin_addr.
void nifm_primary_ip(CPU& c) {
    const uint64_t out = c.x[0];
    uint32_t ip = 0;
    // A UDP "connect" to a public address picks the outgoing interface without sending a packet.
    int s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0) {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(7);
        ::inet_pton(AF_INET, "192.0.2.1", &dst.sin_addr);  // TEST-NET-1: nothing real routes there
        sockaddr_in local{};
        socklen_t len = sizeof local;
        if (::connect(s, (const sockaddr*)&dst, sizeof dst) == 0 && ::getsockname(s, (sockaddr*)&local, &len) == 0)
            ip = local.sin_addr.s_addr;
        ::close(s);
    }
    if (!ip) ip = htonl(INADDR_LOOPBACK);  // offline host: loopback, the launcher tests over it anyway
    if (out) {
        VmInfo v = vm_query(out);
        if (v.state != kMemFree) st<uint32_t>(out, ip);
        else log("net %s: GetCurrentPrimaryIpAddress out pointer %llx unmapped", who(), (unsigned long long)out);
    }
    char buf[INET_ADDRSTRLEN];
    ::inet_ntop(AF_INET, &ip, buf, sizeof buf);
    log("net %s: GetCurrentPrimaryIpAddress -> %s, caller %s", who(), buf, describe(c.x[30]).c_str());
    ret_u32(c, 0);
}

// ---- nn::socket -----------------------------------------------------------------------------------------------
void socket_socket(CPU& c) {
    const int family = int32_t(c.x[0]), type = int32_t(c.x[1]), proto = int32_t(c.x[2]);
    log("net %s(family=%d type=%d proto=%d)", who(), family, type, proto);
    const int htype = host_type(type);
    int h = ::socket(host_family(family), htype, proto);
    if (h < 0) {
        set_last_error(errno);
        log("net %s: socket() failed: %s", who(), std::strerror(errno));
        ret_i32(c, -1);
        return;
    }
    int gfd;
    {
        std::lock_guard lk(g_mtx);
        gfd = g_next_fd++;
        g_fd_map[gfd] = h;
        g_sock_info[gfd] = GuestSock{htype == SOCK_DGRAM, false, 0, 0};
    }
    log("net %s: guest fd %d -> host fd %d", who(), gfd, h);
    ret_i32(c, gfd);
}

// The game's own online (its network menu) reaches for official servers that no longer exist. The launcher
// configures NX_NET_DNS to point the game's online at the private server (docs/online-privado.md). One loud hint,
// the first time the game connects somewhere.
void hint_own_online() {
    static std::atomic<bool> shown{false};
    if (!shown.exchange(true)) {
        const char* dns = std::getenv("NX_NET_DNS");
        log("net: the game is trying its OWN online menu (nn::nex): the official servers are gone%s. "
            "Use the launcher (which configures NX_NET_DNS and NX_NEX_PID from your account) or set "
            "NX_NET_DNS to a private server (docs/online-privado.md / docs/servidor-dedicado.md).",
            dns ? std::string(" — NX_NET_DNS is set: " + std::string(dns)).c_str() : " and NX_NET_DNS is NOT set");
    }
}

void socket_connect(CPU& c) {
    hint_own_online();
    const int gfd = int32_t(c.x[0]);
    const uint64_t addr = c.x[1];
    const uint64_t len = c.x[2];
    log_hex("Connect SockAddr", addr, len);
    int h = host_fd(gfd);
    if (h < 0) {
        set_last_error(ENOTSOCK);
        ret_i32(c, -1);
        return;
    }
    sockaddr_in sin{};
    if (!guest_to_sockaddr(addr, sin)) {
        set_last_error(EAFNOSUPPORT);
        ret_i32(c, -1);
        return;
    }
    log("net %s: fd %d (host %d) -> connect %s", who(), gfd, h, addr_str(sin).c_str());
    int r = ::connect(h, (const sockaddr*)&sin, sizeof sin);
    if (r < 0) {
        set_last_error(errno);
        log("net %s: connect to %s failed: %s", who(), addr_str(sin).c_str(), std::strerror(errno));
    } else {
        log("net %s: connect to %s OK", who(), addr_str(sin).c_str());
    }
    if (r == 0) {
        std::lock_guard lk(g_mtx);
        auto& info = g_sock_info[gfd];
        if (info.dgram) info.connected = true, info.peer_ip = sin.sin_addr.s_addr, info.peer_port = sin.sin_port;
    }
    ret_i32(c, r);
}

void socket_bind(CPU& c) {
    const int gfd = int32_t(c.x[0]);
    log_hex("Bind SockAddr", c.x[1], c.x[2]);
    int h = host_fd(gfd);
    if (h < 0) {
        set_last_error(ENOTSOCK);
        ret_i32(c, -1);
        return;
    }
    sockaddr_in sin{};
    if (!guest_to_sockaddr(c.x[1], sin)) {
        set_last_error(EAFNOSUPPORT);
        ret_i32(c, -1);
        return;
    }
    int r = ::bind(h, (const sockaddr*)&sin, sizeof sin);
    if (r < 0) set_last_error(errno);
    ret_i32(c, r);
}

void socket_listen(CPU& c) {
    int h = host_fd(int32_t(c.x[0]));
    int r = (h < 0) ? -1 : ::listen(h, int32_t(c.x[1]));
    if (r < 0) set_last_error(ENOTSOCK);
    ret_i32(c, r);
}

void socket_accept(CPU& c) {
    int h = host_fd(int32_t(c.x[0]));
    sockaddr_in sin{};
    socklen_t slen = sizeof sin;
    int nh = (h < 0) ? -1 : ::accept(h, (sockaddr*)&sin, &slen);
    if (nh < 0) {
        set_last_error(errno);
        ret_i32(c, -1);
        return;
    }
    int gfd;
    {
        std::lock_guard lk(g_mtx);
        gfd = g_next_fd++;
        g_fd_map[gfd] = nh;
    }
    host_to_guest_sockaddr(sin, c.x[2]);
    if (c.x[3]) st<uint32_t>(c.x[3], uint32_t(slen));
    log("net %s: accepted %s -> guest fd %d", who(), addr_str(sin).c_str(), gfd);
    ret_i32(c, gfd);
}

// A guest buffer is usable only if its first byte is mapped; an unmapped one is reported, not touched.
bool guest_buf_ok(uint64_t p) {
    if (!p) return false;
    return vm_query(p).state != kMemFree;
}

// ---- traffic capture ------------------------------------------------------------------------------------------
// The private-server work needs to see what the game actually sends and receives: every send/recv dumps its first
// bytes (hex + ASCII) to the log, rate-limited per descriptor (the first 64 messages in full, then 1 in 128, so a
// busy PRUDP stream does not drown nx.log). NX_NET_DUMP=0 turns it off. The server side of the same session is
// captured by tools/online_probe.py; together the two logs show both ends of the wire.
bool net_dump_enabled() {
    static const int mode = [] {
        const char* e = std::getenv("NX_NET_DUMP");
        return (e && e[0] == '0') ? 0 : 1;
    }();
    return mode != 0;
}
std::map<int, uint64_t> g_traffic_count;  // guest descriptor -> messages seen (under g_mtx)

void log_traffic(const char* dir, int gfd, const void* buf, size_t len) {
    if (!net_dump_enabled() || !buf || len == 0) return;
    uint64_t n;
    {
        std::lock_guard lk(g_mtx);
        n = ++g_traffic_count[gfd];
    }
    if (n > 64 && (n & 0x7F) != 1) return;
    size_t d = len < 96 ? len : 96;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(buf);
    char hex[96 * 3 + 1], ascii[97];
    int o = 0;
    for (size_t i = 0; i < d; i++) {
        o += std::snprintf(hex + o, sizeof hex - o, "%02x ", b[i]);
        ascii[i] = (b[i] >= 0x20 && b[i] < 0x7F) ? static_cast<char>(b[i]) : '.';
    }
    ascii[d] = '\0';
    log("net fd %d %s %zu bytes%s: %s|%s|", gfd, dir, len, n > 64 ? " (sampled)" : "", hex, ascii);
}

// ---- NX_NET_DNS: point the game's online at a private server ------------------------------------------------------
// "host1=1.2.3.4,host2=5.6.7.8" (commas or semicolons; "*.suffix=ip" matches every host ending in ".suffix";
// a bare "*" matches every name).
// Used by nsd::Resolve and GetAddrInfo, so the whole online flow — station probe, login, rendezvous, gameplay —
// can be aimed at a server you control without touching the game. This is the hook the private server (docs/
// online-privado.md) hangs on.
std::string dns_override(const char* name) {
    if (!name || !name[0]) return "";
    static const std::vector<std::pair<std::string, std::string>> table = [] {
        std::vector<std::pair<std::string, std::string>> t;
        const char* e = std::getenv("NX_NET_DNS");
        if (!e) return t;
        std::string s(e);
        size_t i = 0;
        while (i < s.size()) {
            size_t j = s.find_first_of(",;", i);
            if (j == std::string::npos) j = s.size();
            std::string item = s.substr(i, j - i);
            size_t eq = item.find('=');
            if (eq != std::string::npos) {
                auto trim = [](std::string x) {
                    size_t a = x.find_first_not_of(" \t"), b = x.find_last_not_of(" \t");
                    return a == std::string::npos ? std::string() : x.substr(a, b - a + 1);
                };
                std::string h = trim(item.substr(0, eq)), ip = trim(item.substr(eq + 1));
                if (!h.empty() && !ip.empty()) t.push_back({h, ip});
            }
            i = j + 1;
        }
        return t;
    }();
    auto lower = [](std::string s) {
        for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    };
    const std::string n = lower(name);
    for (const auto& [h, ip] : table) {
        const std::string hl = lower(h);
        if (hl == n) return ip;
        if (hl == "*") return ip;  // bare wildcard: every name
        if (hl.size() > 2 && hl[0] == '*' && hl[1] == '.') {
            const std::string suffix = hl.substr(1);  // ".suffix"
            if (n.size() >= suffix.size() && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0)
                return ip;
        }
    }
    return "";
}

void socket_send(CPU& c) {
    const int gfd = int32_t(c.x[0]);
    int h = host_fd(gfd);
    if (!guest_buf_ok(c.x[1])) {
        set_last_error(EFAULT);
        log("net %s: send buffer %llx unmapped", who(), (unsigned long long)c.x[1]);
        ret_i32(c, -1);
        return;
    }
    const void* buf = reinterpret_cast<const void*>(c.x[1]);
    size_t len = c.x[2];
    int r = (h < 0) ? -1 : (int)::send(h, buf, len, host_msgflag(int32_t(c.x[3])));
    if (r < 0) {
        set_last_error(errno);
    } else {
        log_traffic("TX", gfd, buf, size_t(r));
        GuestSock si{};
        if (sock_info(gfd, si) && si.dgram) {
            nx::red::on_datagram(gfd, true, static_cast<const uint8_t*>(buf), size_t(r));
            nx::ost::net_tx_datagram(gfd, si.peer_ip, si.peer_port, si.connected, (const uint8_t*)buf, size_t(r));
        }
    }
    ret_i32(c, r);
}

void socket_recv(CPU& c) {
    const int gfd = int32_t(c.x[0]);
    int h = host_fd(gfd);
    if (!guest_buf_ok(c.x[1])) {
        set_last_error(EFAULT);
        log("net %s: recv buffer %llx unmapped", who(), (unsigned long long)c.x[1]);
        ret_i32(c, -1);
        return;
    }
    void* buf = reinterpret_cast<void*>(c.x[1]);
    size_t len = c.x[2];
    nx::rollback::prepare_host_write(c.x[1], len);  // syscall writes straight into guest pages (rollback RO pages)
    GuestSock si{};
    const bool known = sock_info(gfd, si);
    int r = -1;
    for (;;) {
        r = (h < 0) ? -1 : (int)::recv(h, buf, len, host_msgflag(int32_t(c.x[3])));
        if (r <= 0) break;
        if (known && si.dgram &&
            nx::ost::net_rx_datagram(gfd, si.peer_ip, si.peer_port, si.connected, (const uint8_t*)buf, size_t(r)))
            continue;  // consumed an OST side-channel packet; wait for the game's real datagram
        if (known && si.dgram) nx::red::on_datagram(gfd, false, static_cast<const uint8_t*>(buf), size_t(r));
        log_traffic("RX", gfd, buf, size_t(r));
        break;
    }
    if (r < 0) set_last_error(errno);
    ret_i32(c, r);
}

void socket_close(CPU& c) {
    const int gfd = int32_t(c.x[0]);
    nx::ost::net_socket_closed(gfd);
    int h;
    int r;
    {
        std::lock_guard send_lk(g_send_mtx);
        {
            std::lock_guard lk(g_mtx);
            auto it = g_fd_map.find(gfd);
            h = it == g_fd_map.end() ? -1 : it->second;
            if (it != g_fd_map.end()) g_fd_map.erase(it);
            g_sock_info.erase(gfd);
        }
        r = (h < 0) ? -1 : ::close(h);
    }
    if (r < 0) set_last_error(errno);
    ret_i32(c, r);
}

void socket_fcntl(CPU& c) {
    // Only the non-blocking toggle matters in practice; everything else is accepted and reported as OK.
    int h = host_fd(int32_t(c.x[0]));
    const int cmd = int32_t(c.x[1]);
    log("net %s: fcntl fd=%d cmd=%d arg=%lld", who(), int32_t(c.x[0]), cmd, (long long)c.x[2]);
    if (h < 0) {
        set_last_error(ENOTSOCK);
        ret_i32(c, -1);
        return;
    }
    // F_SETFL=4 with O_NONBLOCK=0x800 (Linux) — the guest's enum numbers are guessed; the arg is logged.
    const int arg = int32_t(c.x[2]);
    int flags = fcntl(h, F_GETFL, 0);
    int r = -1;
    if (cmd == 4) r = fcntl(h, F_SETFL, (arg & 0x800) ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
    else r = 0;  // anything else: pretend it worked
    if (r < 0) set_last_error(errno);
    ret_i32(c, r);
}

void socket_select(CPU& c) {
    // Not implemented yet: report "no fds ready" (0) so the game does not spin, and log the call.
    log("net %s: select (not implemented, returning 0)", who());
    ret_i32(c, 0);
}

void socket_shutdown(CPU& c) {
    int h = host_fd(int32_t(c.x[0]));
    int r = (h < 0) ? -1 : ::shutdown(h, int32_t(c.x[1]));
    if (r < 0) set_last_error(errno);
    ret_i32(c, r);
}

void socket_getsockopt(CPU& c) {
    log("net %s: getsockopt (not implemented, returning 0)", who());
    ret_i32(c, 0);
}

void socket_setsockopt(CPU& c) { ret_i32(c, 0); }

void socket_getlasterror(CPU& c) { ret_i32(c, t_last_error); }

void socket_inet_htonl(CPU& c) { ret_u32(c, htonl(uint32_t(c.x[0]))); }
void socket_inet_htons(CPU& c) { ret_u32(c, htons(uint16_t(c.x[0]))); }

// GetAddrInfo(node, service, hints, **res): resolve via the host. The AddrInfo list layout is unknown, so this only
// logs what is asked for and returns "not found" until the layout is confirmed from a dump.
void socket_getaddrinfo(CPU& c) {
    const char* node = reinterpret_cast<const char*>(c.x[0]);
    const char* service = reinterpret_cast<const char*>(c.x[1]);
    log("net %s: node=%s service=%s", who(), node ? node : "(null)", service ? service : "(null)");
    // TODO: fill the AddrInfo list once its layout is known. For now: host not found.
    ret_i32(c, 4);  // EAI_FAIL-ish
}

void socket_freeaddrinfo(CPU& c) { ret_u32(c, 0); }

// ---- the POSIX-style overload set (what nn::nex imports) -------------------------------------------------------------
// Verified in main's symbol table: Socket(int,int,int), Connect/Bind(int, sockaddr const*, uint), Accept(int,
// sockaddr*, uint*), Recv/Send(int, ..., int flags), RecvFrom/SendTo, GetSockName, GetSockOpt/SetSockOpt(int
// level, int opt, ...), GetLastErrno, Poll(pollfd*, int, int), GetAddrInfo(char const*, char const*, addrinfo
// const*, addrinfo**), FreeAddrInfo(addrinfo*), InetAton/InetNtoa/InetNtop/InetPton, InetNtohl/Ntohs,
// Initialize(void*, ...), Finalize. Same descriptor table as the typed overloads above (one g_fd_map), and the
// BSD structs are the standard ones — no layout guessing. Without these the online layer fell through to the real
// sdk code, which talked to the bsd:u IPC service with its OWN descriptor table (a different fd space).

void socket_connect_posix(CPU& c) {
    hint_own_online();
    const int gfd = int32_t(c.x[0]);
    int h = host_fd(gfd);
    log_hex("Connect sockaddr (posix)", c.x[1], 16);
    sockaddr_in sin{};
    if (h < 0 || !guest_to_sockaddr_posix(c.x[1], sin)) {
        set_last_error(h < 0 ? ENOTSOCK : EAFNOSUPPORT);
        ret_i32(c, -1);
        return;
    }
    log("net %s: fd %d (host %d) -> connect %s [posix]", who(), gfd, h, addr_str(sin).c_str());
    int r = ::connect(h, (const sockaddr*)&sin, sizeof sin);
    if (r < 0) {
        set_last_error(errno);
        // EINPROGRESS is the normal answer of a non-blocking connect: the game polls and checks SO_ERROR
        // (the 2026-12-20 capture showed exactly that flow). Not a failure — say so.
        log("net %s: connect to %s: %s%s", who(), addr_str(sin).c_str(), std::strerror(errno),
            errno == EINPROGRESS ? " (non-blocking, in progress)" : "");
    } else {
        log("net %s: connect to %s OK", who(), addr_str(sin).c_str());
    }
    if (r == 0) {
        std::lock_guard lk(g_mtx);
        auto& info = g_sock_info[gfd];
        if (info.dgram) info.connected = true, info.peer_ip = sin.sin_addr.s_addr, info.peer_port = sin.sin_port;
    }
    ret_i32(c, r);
}

void socket_bind_posix(CPU& c) {
    const int gfd = int32_t(c.x[0]);
    int h = host_fd(gfd);
    log_hex("Bind sockaddr (posix)", c.x[1], 16);
    sockaddr_in sin{};
    if (h < 0 || !guest_to_sockaddr_posix(c.x[1], sin)) {
        set_last_error(h < 0 ? ENOTSOCK : EAFNOSUPPORT);
        ret_i32(c, -1);
        return;
    }
    int r = ::bind(h, (const sockaddr*)&sin, sizeof sin);
    if (r < 0) set_last_error(errno);
    log("net %s: fd %d (host %d) bind %s -> %d", who(), gfd, h, addr_str(sin).c_str(), r);
    ret_i32(c, r);
}

void socket_accept_posix(CPU& c) {
    int h = host_fd(int32_t(c.x[0]));
    sockaddr_in sin{};
    socklen_t slen = sizeof sin;
    int nh = (h < 0) ? -1 : ::accept(h, (sockaddr*)&sin, &slen);
    if (nh < 0) {
        set_last_error(errno);
        ret_i32(c, -1);
        return;
    }
    int gfd;
    {
        std::lock_guard lk(g_mtx);
        gfd = g_next_fd++;
        g_fd_map[gfd] = nh;
    }
    host_to_guest_sockaddr_posix(sin, c.x[1]);
    if (c.x[2]) {
        const VmInfo v = vm_query(c.x[2]);
        if (v.state != kMemFree) st<uint32_t>(c.x[2], uint32_t(slen));
    }
    log("net %s: accepted %s -> guest fd %d [posix]", who(), addr_str(sin).c_str(), gfd);
    ret_i32(c, gfd);
}

void socket_recvfrom(CPU& c) {
    const int gfd = int32_t(c.x[0]);
    int h = host_fd(gfd);
    if (!guest_buf_ok(c.x[1])) {
        set_last_error(EFAULT);
        log("net %s: recvfrom buffer %llx unmapped", who(), (unsigned long long)c.x[1]);
        ret_i32(c, -1);
        return;
    }
    void* buf = reinterpret_cast<void*>(c.x[1]);
    size_t len = c.x[2];
    nx::rollback::prepare_host_write(c.x[1], len);  // syscall writes straight into guest pages (rollback RO pages)
    GuestSock si{};
    const bool known = sock_info(gfd, si);
    sockaddr_in from{};
    socklen_t flen = sizeof from;
    int r = -1;
    for (;;) {
        from = sockaddr_in{};
        flen = sizeof from;
        r = (h < 0) ? -1 : (int)::recvfrom(h, buf, len, host_msgflag(int32_t(c.x[3])), (sockaddr*)&from, &flen);
        if (r <= 0) break;
        if (known && si.dgram) {
            const bool consumed = nx::ost::net_rx_datagram(
                gfd, from.sin_addr.s_addr, from.sin_port, si.connected, (const uint8_t*)buf, size_t(r));
            if (consumed) continue;  // OST side-channel packet: swallow it and read the game's next datagram
            nx::red::on_datagram(gfd, false, static_cast<const uint8_t*>(buf), size_t(r));
        }
        // NAT-check probes: the game drains the UDP socket until the first EAGAIN. On a real network the NNCS
        // replies arrive spaced by RTT; on loopback our server's three reply sources (same port, other port, other
        // IP) are sent back-to-back and the game can hit EAGAIN between them, missing the other-port reply (natf
        // becomes 2). Give the remaining replies 2 ms to land before returning to the game.
        if (len == 16 && from.sin_port != htons(33335))
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        break;
    }
    if (r < 0) {
        set_last_error(h < 0 ? ENOTSOCK : errno);
    } else {
        host_to_guest_sockaddr_posix(from, c.x[4]);
        if (c.x[5]) {
            VmInfo v = vm_query(c.x[5]);
            if (v.state != kMemFree) st<uint32_t>(c.x[5], uint32_t(flen));
        }
        if (r > 0) log_traffic("RX", gfd, buf, size_t(r));
    }
    ret_i32(c, r);
}

void socket_sendto(CPU& c) {
    const int gfd = int32_t(c.x[0]);
    int h = host_fd(gfd);
    if (!guest_buf_ok(c.x[1])) {
        set_last_error(EFAULT);
        log("net %s: sendto buffer %llx unmapped", who(), (unsigned long long)c.x[1]);
        ret_i32(c, -1);
        return;
    }
    const void* buf = reinterpret_cast<const void*>(c.x[1]);
    size_t len = c.x[2];
    sockaddr_in to{};
    if (!guest_to_sockaddr_posix(c.x[4], to)) {
        set_last_error(EAFNOSUPPORT);
        ret_i32(c, -1);
        return;
    }
    int r = (h < 0) ? -1 : (int)::sendto(h, buf, len, host_msgflag(int32_t(c.x[3])), (const sockaddr*)&to, sizeof to);
    if (r < 0) {
        set_last_error(errno);
    } else {
        log_traffic("TX", gfd, buf, size_t(r));
        GuestSock si{};
        if (sock_info(gfd, si) && si.dgram) {
            nx::red::on_datagram(gfd, true, static_cast<const uint8_t*>(buf), size_t(r));
            const bool conn = si.connected && si.peer_ip == to.sin_addr.s_addr && si.peer_port == to.sin_port;
            nx::ost::net_tx_datagram(gfd, to.sin_addr.s_addr, to.sin_port, conn, (const uint8_t*)buf, size_t(r));
        }
    }
    ret_i32(c, r);
}

void socket_getsockname(CPU& c) {
    int h = host_fd(int32_t(c.x[0]));
    sockaddr_in sin{};
    socklen_t slen = sizeof sin;
    int r = (h < 0) ? -1 : ::getsockname(h, (sockaddr*)&sin, &slen);
    if (r < 0) {
        set_last_error(h < 0 ? ENOTSOCK : errno);
    } else {
        host_to_guest_sockaddr_posix(sin, c.x[1]);
        if (c.x[2]) {
            VmInfo v = vm_query(c.x[2]);
            if (v.state != kMemFree) st<uint32_t>(c.x[2], uint32_t(slen));
        }
    }
    ret_i32(c, r);
}

// nn::socket::GetPeerName / detail::GetPeerName / nnsocketGetPeerName. The game's curl calls this through the
// sdk's nnsocket* wrappers after a non-blocking connect succeeds; those wrappers use the sdk's internal bsd:u
// client, which is never initialized because nn::socket::Initialize is HLE'd, so detail::GetPeerName hits a
// NULL provider and aborts (2026-12-24 capture, sdk+387514). Route it to the host socket in our fd table.
void socket_getpeername(CPU& c) {
    const int gfd = int32_t(c.x[0]);
    int h = host_fd(gfd);
    sockaddr_in sin{};
    socklen_t slen = sizeof sin;
    int r = (h < 0) ? -1 : ::getpeername(h, (sockaddr*)&sin, &slen);
    if (r < 0) {
        set_last_error(h < 0 ? ENOTSOCK : errno);
        log("net %s: GetPeerName(fd %d host %d) failed: %s", who(), gfd, h, std::strerror(errno));
    } else {
        host_to_guest_sockaddr_posix(sin, c.x[1]);
        if (c.x[2]) {
            VmInfo v = vm_query(c.x[2]);
            if (v.state != kMemFree) st<uint32_t>(c.x[2], uint32_t(slen));
        }
        log("net %s: GetPeerName(fd %d host %d) -> %s", who(), gfd, h, addr_str(sin).c_str());
    }
    ret_i32(c, r);
}

// The Switch sdk's nn::socket speaks BSD option numbers (SOL_SOCKET 0xffff, SO_ERROR 0x1007, SO_RCVTIMEO
// 0x800 — confirmed by the 2026-12-20 capture: the game's non-blocking connect completed and its SO_ERROR
// check came back ENOPROTOOPT because the pass-through sent the BSD numbers to Linux), while Linux numbers
// them differently. Map guest -> host; the value formats that matter here (timeval, int) are the same size
// on both, so only the numbers are translated. Levels other than SOL_SOCKET (IPPROTO_IP/TCP/UDP) agree.
int host_sockopt_level(int level) { return level == 0xffff ? SOL_SOCKET : level; }
int host_sockopt_opt(int level, int opt) {
    if (level != SOL_SOCKET) return opt;
    switch (opt) {
        case 0x0001: return SO_DEBUG;
        case 0x0002: return SO_ACCEPTCONN;
        case 0x0004: return SO_REUSEADDR;
        case 0x0008: return SO_KEEPALIVE;
        case 0x0010: return SO_DONTROUTE;
        case 0x0020: return SO_BROADCAST;
        case 0x0080: return SO_LINGER;
        case 0x0100: return SO_OOBINLINE;
        case 0x0200: return SO_REUSEPORT;
        case 0x0800: return SO_RCVTIMEO;
        case 0x1001: return SO_SNDBUF;
        case 0x1002: return SO_RCVBUF;
        case 0x1003: return SO_SNDLOWAT;
        case 0x1004: return SO_RCVLOWAT;
        case 0x1006: return SO_SNDTIMEO;
        case 0x1007: return SO_ERROR;
        case 0x1008: return SO_TYPE;
        default: return opt;  // unknown: passed through, the log shows it
    }
}

void socket_getsockopt_posix(CPU& c) {
    int h = host_fd(int32_t(c.x[0]));
    const int level = int32_t(c.x[1]), opt = int32_t(c.x[2]);
    const int hlevel = host_sockopt_level(level), hopt = host_sockopt_opt(hlevel, opt);
    void* val = reinterpret_cast<void*>(c.x[3]);
    // optlen (getsockopt's 5th arg) is a POINTER to the length: read the length it points at, not the pointer
    // value. Using the pointer as the length made the bounds check see a garbage len (the address' low bits),
    // return EINVAL, and the game's SO_ERROR check then failed — aborting every connection before its TLS
    // handshake (2026-12-24 capture: GetSockOpt(SO_ERROR) len=594230408 -> EINVAL -> connect torn down, 0 bytes).
    socklen_t slen = 0;
    if (c.x[4]) {
        const VmInfo v4 = vm_query(c.x[4]);
        if (v4.state != kMemFree) slen = ld<uint32_t>(c.x[4]);
    }
    // getsockopt writes up to slen bytes at val: the whole buffer must be mapped (an unmapped tail would
    // take the host down with it).
    if (val && slen) {
        const VmInfo vv = vm_query(c.x[3]);
        const uint64_t room = vv.state != kMemFree && vv.addr + vv.size > c.x[3] ? vv.addr + vv.size - c.x[3] : 0;
        if (slen > room) {
            log("net %s: GetSockOpt: buffer %llx len=%u exceeds its mapped region (%llu bytes) — EINVAL", who(),
                (unsigned long long)c.x[3], slen, (unsigned long long)room);
            set_last_error(EINVAL);
            ret_i32(c, -1);
            return;
        }
    }
    // The kernel writes the option value straight into the guest buffer: unprotect/log it first while rollback
    // tracking has guest pages read-only, or getsockopt fails with EFAULT (the game sees the socket as dead).
    if (val && slen) nx::rollback::prepare_host_write(reinterpret_cast<uint64_t>(val), slen);
    // getsockopt requires a non-null optlen even when the caller passed none: hand it a zeroed one.
    int r = (h < 0 || !val) ? -1 : ::getsockopt(h, hlevel, hopt, val, &slen);
    if (r < 0) set_last_error(errno);
    else if (c.x[4]) {
        VmInfo v = vm_query(c.x[4]);
        if (v.state != kMemFree) st<uint32_t>(c.x[4], slen);
    }
    log("net %s: GetSockOpt(level=%#x opt=%#x -> %d/%d) -> %d%s", who(), level, opt, hlevel, hopt, r,
        r < 0 ? std::strerror(errno) : "");
    ret_i32(c, r);
}

void socket_setsockopt_posix(CPU& c) {
    int h = host_fd(int32_t(c.x[0]));
    const int level = int32_t(c.x[1]), opt = int32_t(c.x[2]);
    const int hlevel = host_sockopt_level(level), hopt = host_sockopt_opt(hlevel, opt);
    const void* val = reinterpret_cast<const void*>(c.x[3]);
    const uint32_t len = uint32_t(c.x[4]);
    // The value's bytes go to the log too: the sdk's value formats (e.g. its 4-byte SO_RCVTIMEO, not a
    // timeval) are read off these dumps when a translation is needed. The whole value must be mapped:
    // setsockopt reads `len` bytes from it, and an unmapped tail would take the host down with it.
    uint32_t vlen = len;
    if (val) {
        const VmInfo vv = vm_query(c.x[3]);
        const uint64_t room = vv.state != kMemFree && vv.addr + vv.size > c.x[3] ? vv.addr + vv.size - c.x[3] : 0;
        if (len > room) {
            log("net %s: SetSockOpt: value %llx len=%u exceeds its mapped region (%llu bytes) — EINVAL", who(),
                (unsigned long long)c.x[3], len, (unsigned long long)room);
            set_last_error(EINVAL);
            ret_i32(c, -1);
            return;
        }
    }
    char vhex[8 * 3 + 1] = {};
    int vo = 0;
    if (val && vlen) {
        const uint8_t* vb = reinterpret_cast<const uint8_t*>(val);
        for (uint32_t i = 0; i < vlen && i < 8; i++) vo += std::snprintf(vhex + vo, sizeof vhex - vo, "%02x ", vb[i]);
    }
    int r = (h < 0) ? -1 : ::setsockopt(h, hlevel, hopt, val, vlen);
    if (r < 0) set_last_error(errno);
    log("net %s: SetSockOpt(level=%#x opt=%#x -> %d/%d len=%u val=%s) -> %d%s", who(), level, opt, hlevel, hopt, len,
        vo ? vhex : "-", r, r < 0 ? std::strerror(errno) : "");
    ret_i32(c, r);
}

void socket_getlasterrno(CPU& c) { ret_u32(c, uint32_t(t_last_error)); }

// Poll(pollfd*, int nfds, int timeout): the guest's pollfd is the POSIX one (int fd; short events; short
// revents — 8 bytes) and the event bits match Linux's (POLLIN 0x1, POLLPRI 0x2, POLLOUT 0x4, ...), so this maps
// onto host poll() directly. nex's socket threads wait here to multiplex their connections; without it the online
// layer cannot block on the network at all.
void socket_poll(CPU& c) {
    const uint64_t pfds = c.x[0];
    const int nfds = int32_t(c.x[1]);
    const int timeout = int32_t(c.x[2]);
    if (!pfds || nfds <= 0 || nfds > 8192) {
        set_last_error(EINVAL);
        ret_i32(c, -1);
        return;
    }
    const VmInfo v = vm_query(pfds);
    if (v.state == kMemFree || v.addr + v.size < pfds + uint64_t(nfds) * 8) {
        set_last_error(EFAULT);
        ret_i32(c, -1);
        return;
    }
    std::vector<struct pollfd> h{static_cast<size_t>(nfds)};
    for (int i = 0; i < nfds; i++) {
        const int gfd = ld<int32_t>(pfds + uint64_t(i) * 8);
        h[size_t(i)].fd = gfd == -1 ? -1 : host_fd(gfd);
        h[size_t(i)].events = uint16_t(ld<int16_t>(pfds + uint64_t(i) * 8 + 4)) & 0x1F;  // POLLIN|POLLPRI|POLLOUT
        h[size_t(i)].revents = 0;
    }
    int r = ::poll(h.data(), size_t(nfds), timeout);
    for (int i = 0; i < nfds; i++) st<int16_t>(pfds + uint64_t(i) * 8 + 6, h[size_t(i)].revents);
    static std::atomic<uint64_t> npolls{0};
    const uint64_t k = ++npolls;
    if (k <= 32 || (k & 0xFF) == 1)
        log("net %s: Poll(%d, %d ms) -> %d%s", who(), nfds, timeout, r,
            r > 0 ? " (ready)" : r == 0 ? " (timeout)" : "");
    ret_i32(c, r);
}

// The guest's POSIX struct addrinfo has ai_canonname BEFORE ai_addr (BSD order), unlike glibc (ai_addr then
// ai_canonname). Returning a glibc struct made the game treat the canonname string as a sockaddr_in: the NAT-check
// host resolution (nncs1/2) read "1-%.n" out of the name as an IPv4 address and sent probes to 49.45.37.46:33335.
struct GuestAddrinfo {
    int32_t ai_flags = 0;
    int32_t ai_family = 0;
    int32_t ai_socktype = 0;
    int32_t ai_protocol = 0;
    uint32_t ai_addrlen = 0;
    char* ai_canonname = nullptr;
    void* ai_addr = nullptr;
    GuestAddrinfo* ai_next = nullptr;
};

GuestAddrinfo* make_guest_addrinfo(int family, int socktype, int protocol, uint32_t addr_net, uint16_t port,
                                   const char* canon) {
    auto* ga = static_cast<GuestAddrinfo*>(std::calloc(1, sizeof(GuestAddrinfo)));
    ga->ai_family = family;
    ga->ai_socktype = socktype;
    ga->ai_protocol = protocol;
    ga->ai_canonname = canon ? strdup(canon) : nullptr;
    if (family == AF_INET) {
        auto* p = static_cast<uint8_t*>(std::calloc(1, 16));
        p[0] = 16;  // sin_len
        p[1] = 2;   // sin_family
        p[2] = uint8_t(port >> 8);
        p[3] = uint8_t(port & 0xFF);
        std::memcpy(p + 4, &addr_net, 4);
        ga->ai_addr = p;
        ga->ai_addrlen = 16;
    }
    return ga;
}

void free_guest_addrinfo(GuestAddrinfo* ga) {
    while (ga) {
        GuestAddrinfo* next = ga->ai_next;
        if (ga->ai_addr) std::free(ga->ai_addr);
        if (ga->ai_canonname) std::free(ga->ai_canonname);
        std::free(ga);
        ga = next;
    }
}

// GetAddrInfo(node, service, hints, **res): the POSIX overload. Results are returned in the guest's BSD-order
// addrinfo layout above; FreeAddrInfo frees the same chain. NX_NET_DNS overrides are synthesized in that layout.
void socket_getaddrinfo_posix(CPU& c) {
    const char* node = reinterpret_cast<const char*>(c.x[0]);
    const char* service = reinterpret_cast<const char*>(c.x[1]);
    const struct addrinfo* hints = reinterpret_cast<const struct addrinfo*>(c.x[2]);
    if (hints) {
        VmInfo v = vm_query(c.x[2]);
        if (v.state == kMemFree) hints = nullptr;  // unmapped hints: treat as none
    }
    log("net %s: GetAddrInfo(node=%s service=%s) [posix]%s, caller %s", who(), node ? node : "(null)",
        service ? service : "(null)",
        hints ? " hints(family,dns,addr)" : "", describe(c.x[30]).c_str());
    GuestAddrinfo* res = nullptr;
    // An IP literal needs no override and no lookup: the host resolver answers it as it is (and a blanket
    // NX_NET_DNS="*" must not rewrite an address the game already resolved — see nsd_resolve).
    std::string ip;
    uint32_t node_ip = 0;
    const bool node_is_ip = node && ::inet_pton(AF_INET, node, &node_ip) == 1;
    if (!node_is_ip) ip = dns_override(node);
    // An override may carry a port ("1.2.3.4:8443" — the private-server trick): split it, the port wins over
    // whatever service was asked for. A non-IPv4 override value falls through to the real resolver.
    std::string port_part;
    if (!ip.empty()) {
        const size_t colon = ip.rfind(':');
        if (colon != std::string::npos) {
            port_part = ip.substr(colon + 1);
            ip = ip.substr(0, colon);
        }
        uint32_t check = 0;
        if (::inet_pton(AF_INET, ip.c_str(), &check) != 1) {
            log("net %s: GetAddrInfo(%s): NX_NET_DNS value \"%s\" is not an IPv4 — using the real resolver",
                who(), node ? node : "?", ip.c_str());
            ip.clear();
        }
    }
    if (!ip.empty()) {
        uint32_t a = 0;
        ::inet_pton(AF_INET, ip.c_str(), &a);
        uint16_t port = port_part.empty() ? 0 : uint16_t(std::atoi(port_part.c_str()));
        res = make_guest_addrinfo(AF_INET, hints ? hints->ai_socktype : SOCK_STREAM, hints ? hints->ai_protocol : 0,
                                  a, port, node);
        log("net %s: GetAddrInfo(%s) -> NX_NET_DNS override %s%s", who(), node ? node : "?", ip.c_str(),
            port_part.empty() ? "" : (":" + port_part).c_str());
    } else {
        struct addrinfo* host_res = nullptr;
        const int r = ::getaddrinfo(node, service, hints, &host_res);
        if (r != 0) {
            log("net %s: GetAddrInfo(%s) failed: %s", who(), node ? node : "?", gai_strerror(r));
            ret_i32(c, r);
            return;
        }
        GuestAddrinfo* tail = nullptr;
        for (struct addrinfo* h = host_res; h; h = h->ai_next) {
            if (h->ai_family != AF_INET || !h->ai_addr) continue;
            const auto* sin = reinterpret_cast<const struct sockaddr_in*>(h->ai_addr);
            uint16_t port = ntohs(sin->sin_port);
            GuestAddrinfo* ga = make_guest_addrinfo(AF_INET, h->ai_socktype, h->ai_protocol, sin->sin_addr.s_addr,
                                                    port, h->ai_canonname);
            if (tail) tail->ai_next = ga;
            else res = ga;
            tail = ga;
        }
        ::freeaddrinfo(host_res);
    }
    if (c.x[3]) {
        const VmInfo v = vm_query(c.x[3]);
        if (v.state != kMemFree) st<uint64_t>(c.x[3], reinterpret_cast<uint64_t>(res));
        else log("net %s: GetAddrInfo out pointer %llx unmapped", who(), (unsigned long long)c.x[3]);
    }
    ret_i32(c, 0);
}

void socket_freeaddrinfo_posix(CPU& c) {
    if (c.x[0]) free_guest_addrinfo(reinterpret_cast<GuestAddrinfo*>(c.x[0]));
    ret_u32(c, 0);
}

// ---- the Inet* helpers ------------------------------------------------------------------------------------------
void socket_inet_aton(CPU& c) {
    const char* s = reinterpret_cast<const char*>(c.x[0]);
    const uint64_t out = c.x[1];
    log_hex("InetAton out (before)", out, 8);  // shows whether InAddr carries a family field before the address
    uint32_t addr = 0;
    bool ok = s && guest_buf_ok(c.x[0]) && out && ::inet_pton(AF_INET, s, &addr) == 1;
    if (ok) {
        const VmInfo v = vm_query(out);
        if (v.state != kMemFree) st<uint32_t>(out, addr);
        else ok = false;
    }
    log("net %s: InetAton(%s) -> %s", who(), s && guest_buf_ok(c.x[0]) ? s : "(unmapped)", ok ? "ok" : "fail");
    ret_bool(c, ok);
}

// InetNtoa(in_addr): the argument is the address by value (w0). The return type is not certain (the sdk's own
// implementation lives in sdk.bin, whose symbol table is not in the flat images), so this returns the u32
// unchanged (network order) and logs the call; if the game wanted a string pointer the log shows it and this
// becomes a two-line fix.
void socket_inet_ntoa(CPU& c) {
    const uint32_t a = uint32_t(c.x[0]);
    in_addr ad;
    ad.s_addr = a;
    char buf[INET_ADDRSTRLEN];
    ::inet_ntop(AF_INET, &ad, buf, sizeof buf);
    log("net %s: InetNtoa(%s) -> %#x (u32 as-is)", who(), buf, a);
    ret_u32(c, a);
}

void socket_inet_ntop(CPU& c) {
    const int family = int32_t(c.x[0]);
    const void* src = reinterpret_cast<const void*>(c.x[1]);
    char* dst = reinterpret_cast<char*>(c.x[2]);
    const uint32_t len = uint32_t(c.x[3]);
    const size_t sz = (family == AF_INET || family == 2) ? 4 : 16;
    char tmp[INET6_ADDRSTRLEN] = {};
    const char* r = nullptr;
    if (guest_buf_ok(c.x[1])) {  // src is read by inet_ntop: only with a mapped pointer
        const VmInfo v = vm_query(c.x[1]);
        if (v.state != kMemFree && v.addr + v.size >= reinterpret_cast<uint64_t>(src) + sz)
            r = (family == AF_INET || family == 2) ? ::inet_ntop(AF_INET, src, tmp, sizeof tmp)
                                                   : ::inet_ntop(AF_INET6, src, tmp, sizeof tmp);
    }
    if (r && dst && len) {
        const VmInfo v = vm_query(c.x[2]);
        if (v.state != kMemFree && v.addr + v.size >= reinterpret_cast<uint64_t>(dst) + len) {
            std::strncpy(dst, r, len - 1);
            dst[len - 1] = '\0';
        } else {
            log("net %s: InetNtop: dst %llx (%u bytes) unmapped — result not written", who(),
                (unsigned long long)c.x[2], len);
            r = nullptr;
        }
    }
    log("net %s: InetNtop(family=%d) -> %s", who(), family, r ? r : "(null)");
    ret_bool(c, r != nullptr);
}

void socket_inet_pton(CPU& c) {
    const int family = int32_t(c.x[0]);
    const char* src = reinterpret_cast<const char*>(c.x[1]);
    void* dst = reinterpret_cast<void*>(c.x[2]);
    const bool v4 = family == AF_INET || family == 2;
    const size_t sz = v4 ? 4 : 16;
    int r = 0;
    if (!guest_buf_ok(c.x[1])) {
        log("net %s: InetPton: src %llx unmapped", who(), (unsigned long long)c.x[1]);
    } else {
        const VmInfo v = vm_query(c.x[2]);
        if (!dst || v.state == kMemFree || v.addr + v.size < reinterpret_cast<uint64_t>(dst) + sz)
            log("net %s: InetPton: dst %llx unmapped — not written", who(), (unsigned long long)c.x[2]);
        else
            r = v4 ? ::inet_pton(AF_INET, src, dst) : ::inet_pton(AF_INET6, src, dst);
    }
    log("net %s: InetPton(family=%d, %s) -> %d", who(), family,
        guest_buf_ok(c.x[1]) ? (src ? src : "(null)") : "(unmapped)", r);
    ret_i32(c, r);
}

void socket_inet_ntohl(CPU& c) { ret_u32(c, ntohl(uint32_t(c.x[0]))); }
void socket_inet_ntohs(CPU& c) { ret_u32(c, ntohs(uint16_t(c.x[0]))); }

// socket::Initialize(void*, size_t, size_t, int) / Finalize: the old sdk's init pair (the typed Initialize(Config)
// above is the newer one). Nothing to set up here — host sockets need no pool — so both report success.
void socket_initialize_misc(CPU& c) {
    log("net %s: Initialize(%llx, %llu, %llu, %d) -> 0", who(), (unsigned long long)c.x[0],
        (unsigned long long)c.x[1], (unsigned long long)c.x[2], int32_t(c.x[3]));
    ret_u32(c, 0);
}
void socket_finalize(CPU& c) {
    log("net %s: Finalize -> 0", who());
    ret_u32(c, 0);
}

// ---- nn::nsd (name resolution) — where the private server takes over -----------------------------------------------
// The game's online (nn::nex) resolves its service names through nsd::Resolve before connecting anywhere. The
// official backends are gone; with NX_NET_DNS (above) the name resolves to your server, everything else resolves
// for real through the host.
//
// The mangled signature is Resolve(long, Fqdn*, Fqdn const&), but what P4AU actually does (read off the
// disassembly of its only call site, main+0x43dfc4, 2026-12-20) is:
//
//   snprintf(buf256, 0x100, "g%08x-%%.s.n.srv.nintendo.net", id);   // the service FQDN
//   Resolve((long)out256, (Fqdn*)buf256, 0);                        // out256 at sp+0x160, buf256 at sp+0x260
//   format(stream, "https://%s/", out256);                          // the resolved host goes into the URL
//   ...connect...                                                   // the Result is not even tested here
//
// So: a1 = the C string with the FQDN to resolve, a0 = the buffer that receives the resolved host as a C string,
// a2 = unused (0). The Fqdn class is evidently char-buffer compatible. That is the contract implemented below —
// all three arguments are still hex-dumped, and the older "find a hostname anywhere in the object" scan remains
// as a fallback for other call sites or game versions. NX_NET_DNS values may carry a port ("127.0.0.1:8443"):
// it is written as it is, and the game's https://<host>/ URL accepts host:port — that reaches a probe listening
// on a high port without root.
struct HostRun {
    size_t off = 0, len = 0;
    bool indirect = false;  // the string lives behind a pointer found at ptr_off
    size_t ptr_off = 0;
};

bool host_char(uint8_t b) {
    return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '.' || b == '-';
}

// A real hostname: dot-separated labels, each 1..63 chars of [A-Za-z0-9-] not starting/ending with '-', and at
// least one dot (an FQDN). Used to reject random binary bytes that happen to look like a run of host chars.
bool valid_hostname(const uint8_t* b, size_t n) {
    if (n < 2 || n > 253 || std::memchr(b, '.', n) == nullptr) return false;
    size_t label = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || b[i] == '.') {
            if (label == 0 || label > 63) return false;
            label = 0;
        } else {
            const uint8_t ch = b[i];
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-';
            if (!ok) return false;
            if (label == 0 && ch == '-') return false;
            label++;
        }
    }
    // no label may end with '-'
    for (size_t i = 0; i < n; i++)
        if (b[i] == '-' && (i + 1 == n || b[i + 1] == '.')) return false;
    return true;
}

// Longest VALID hostname run in [b, b+n) (see valid_hostname); runs that are not valid hostnames are ignored, so
// binary data inside the Fqdn is never mistaken for the name. Empty result = nothing found.
HostRun find_host_run(const uint8_t* b, size_t n) {
    HostRun best, cur;
    auto consider = [&]() {
        if (cur.len < 2 || !valid_hostname(b + cur.off, cur.len)) return;
        if (cur.len > best.len) best = cur;
    };
    for (size_t i = 0; i < n; i++) {
        if (host_char(b[i])) {
            if (cur.len == 0) cur.off = i;
            cur.len++;
        } else {
            consider();
            cur.len = 0;
        }
    }
    consider();
    return best;
}

// Read up to n bytes of a guest object into out; returns how many bytes were read (0 if unmapped).
size_t read_guest(uint64_t p, uint8_t* out, size_t n) {
    if (!p) return 0;
    VmInfo v = vm_query(p);
    if (v.state == kMemFree) return 0;
    const uint64_t room = v.addr + v.size > p ? v.addr + v.size - p : 0;
    if (n > room) n = room;
    if (!n) return 0;
    std::memcpy(out, reinterpret_cast<void*>(p), n);
    return n;
}

void hex_dump(const char* tag, uint64_t ptr, const uint8_t* b, size_t n) {
    char hex[128 * 3 + 1];
    int o = 0;
    for (size_t i = 0; i < n; i++) o += std::snprintf(hex + o, sizeof hex - o, "%02x ", b[i]);
    log("net %s [%s]: %zu bytes @%llx: %s", who(), tag, n, (unsigned long long)ptr, n ? hex : "(empty/unmapped)");
}

// A NUL-terminated string from a guest pointer (up to `max` bytes); empty when unmapped or unterminated.
std::string guest_cstr(uint64_t p, size_t max = 256) {
    if (!p) return "";
    const VmInfo v = vm_query(p);
    if (v.state == kMemFree) return "";
    const uint64_t room = v.addr + v.size > p ? v.addr + v.size - p : 0;
    if (max > room) max = room;
    if (!max) return "";
    const char* s = reinterpret_cast<const char*>(p);
    for (size_t i = 0; i < max; i++)
        if (!s[i]) return std::string(s, i);
    return "";
}

// True when s is a plausible name to resolve: printable ASCII, sane length. The game's format string can leave
// oddities in the result ("g%08x-%%.s.n.srv.nintendo.net" may produce a literal '%'), so this accepts anything
// printable — binary garbage (a wrong layout guess) is still rejected.
bool looks_like_name(const std::string& s) {
    if (s.empty() || s.size() > 255) return false;
    for (char ch : s)
        if (static_cast<unsigned char>(ch) < 0x20 || static_cast<unsigned char>(ch) > 0x7E) return false;
    return true;
}

void nsd_resolve(CPU& c) {
    const uint64_t a0 = c.x[0], a1 = c.x[1], a2 = c.x[2];
    log("net %s: Resolve(a0=%llx, a1=%llx, a2=%llx), caller %s", who(), (unsigned long long)a0,
        (unsigned long long)a1, (unsigned long long)a2, describe(c.x[30]).c_str());
    uint8_t b0[128], b1[128], b2[128];
    const size_t n0 = read_guest(a0, b0, sizeof b0);
    const size_t n1 = read_guest(a1, b1, sizeof b1);
    const size_t n2 = read_guest(a2, b2, sizeof b2);
    hex_dump("Resolve a0 (out)", a0, b0, n0);
    hex_dump("Resolve a1 (in)", a1, b1, n1);
    if (a2) hex_dump("Resolve a2", a2, b2, n2);

    // The FQDN to resolve: the C string at a1 (P4AU's usage), else at a2, else the old "find a hostname
    // anywhere in the object" scan over a1/a2 (inline or behind one of their first pointers).
    std::string host = guest_cstr(a1);
    if (!looks_like_name(host)) {
        host = guest_cstr(a2);
        if (!looks_like_name(host)) host.clear();
    }
    HostRun run;
    std::vector<uint8_t> scan_buf;
    if (host.empty()) {
        const uint8_t* cands[2] = {n1 ? b1 : nullptr, n2 ? b2 : nullptr};
        for (int k = 0; k < 2 && host.empty(); k++) {
            const uint8_t* buf = cands[k];
            if (!buf) continue;
            const size_t bn = k ? n2 : n1;
            run = find_host_run(buf, bn);
            if (run.len >= 2) {
                scan_buf.assign(buf, buf + bn);
                host.assign(reinterpret_cast<const char*>(buf + run.off), run.len);
                run.indirect = false;
                continue;
            }
            for (size_t off = 0; off + 8 <= bn; off += 8) {
                const uint64_t p = ld<uint64_t>(reinterpret_cast<uint64_t>(buf) + off);
                uint8_t tmp[128];
                const size_t tn = read_guest(p, tmp, sizeof tmp);
                if (!tn) continue;
                const HostRun r = find_host_run(tmp, tn);
                if (r.len >= 2) {
                    scan_buf.assign(tmp, tmp + tn);
                    run = r;
                    run.indirect = true;
                    host.assign(reinterpret_cast<const char*>(tmp + r.off), r.len);
                    break;
                }
            }
        }
    }
    if (host.empty()) {
        log("net %s: Resolve: no hostname found (a1=%llx a2=%llx) — cannot resolve; the dumps above show what "
            "the game passed",
            who(), (unsigned long long)a1, (unsigned long long)a2);
        ret_u32(c, (1u << 9) | 110u);
        return;
    }

    // Resolve: NX_NET_DNS override first (the private server — the value may carry a port, "1.2.3.4:8443"),
    // then the host's resolver. An IP literal is answered as it is: real DNS needs no lookup for it, and a
    // blanket NX_NET_DNS="*" must not append a port to an address the game already resolved (2026-12-20: the
    // game re-resolved the "127.0.0.1" it had just been given and got "127.0.0.1:8443" back — a malformed
    // "IP" that left its connect logic waiting).
    std::string ip;
    uint32_t literal = 0;
    if (host.size() <= INET_ADDRSTRLEN && ::inet_pton(AF_INET, host.c_str(), &literal) == 1) {
        ip = host;
        log("net %s: Resolve(%s) is an IP literal — returned as it is (no override)", who(), host.c_str());
    }
    if (ip.empty()) ip = dns_override(host.c_str());
    if (!ip.empty() && literal == 0) {
        log("net %s: Resolve(%s) -> NX_NET_DNS override %s", who(), host.c_str(), ip.c_str());
    } else if (ip.empty()) {
        struct addrinfo hints {};
        struct addrinfo* res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        const int r = ::getaddrinfo(host.c_str(), nullptr, &hints, &res);
        if (r != 0 || !res) {
            log("net %s: Resolve(%s) failed: %s (%d)", who(), host.c_str(), gai_strerror(r), r);
            if (res) ::freeaddrinfo(res);
            ret_u32(c, (1u << 9) | 110u);
            return;
        }
        char buf[INET_ADDRSTRLEN];
        ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr, buf, sizeof buf);
        ip = buf;
        ::freeaddrinfo(res);
        log("net %s: Resolve(%s) -> %s", who(), host.c_str(), ip.c_str());
    }

    // The answer: the resolved host as a C string at a0 — the game formats "https://%s/" with it right after
    // the call (main+0x43e19c). Its buffer is 256 bytes on P4AU's stack (sp+0x160..sp+0x260, the input buffer
    // follows), so cap the string at 254 chars + NUL to stay inside it.
    if (ip.size() > 254) {
        log("net %s: Resolve: \"%s\" is %zu chars — truncated to 254", who(), ip.c_str(), ip.size());
        ip.resize(254);
    }
    if (a0) {
        const VmInfo v = vm_query(a0);
        const uint64_t room = v.state != kMemFree && v.addr + v.size > a0 ? v.addr + v.size - a0 : 0;
        if (room >= ip.size() + 1) {
            std::memcpy(reinterpret_cast<void*>(a0), ip.data(), ip.size());
            st<uint8_t>(a0 + ip.size(), 0);
            log("net %s: Resolve: wrote \"%s\" at a0=%llx (%llu bytes of room)", who(), ip.c_str(),
                (unsigned long long)a0, (unsigned long long)room);
        } else {
            log("net %s: Resolve: a0=%llx has no room for \"%s\" (state %#x, room %llu) — the game will read "
                "whatever was there",
                who(), (unsigned long long)a0, ip.c_str(), v.state, (unsigned long long)room);
        }
    } else {
        log("net %s: Resolve: a0 is null — resolved %s but had nowhere to write it", who(), ip.c_str());
    }
    ret_u32(c, 0);
}

// ---- nn::ssl / nn::err ------------------------------------------------------------------------------------
// nn::ssl is NOT HLE'd at the nn::ssl API level: the sdk's real nn::ssl client (nnsslInitialize, Context::Create,
// nnsslConnection*, ...) runs and talks to the "ssl" service, which svc_ssl.cpp implements (plaintext TLS).
void err_show_error(CPU& c) {
    log("net %s: err::ShowError result=%#x, caller %s", who(), uint32_t(c.x[0]), describe(c.x[30]).c_str());
}

// ErrorResultVariant::operator=(Result const&): the game's netcode stores the error it is about to show through this.
// The online mode keeps failing in a loop (SubmitNetworkRequest -> IsNetworkAvailable TRUE -> ShowError {1, 0x767c, 0,
// 1} -> retry) with NO network call in between, so the failing Result is produced inside the game's own session
// object. Logging the assigned value here is the only way to see WHICH error that is (the variant's u32@4 held 0x767c
// after the real SDK's operator= ran, but that is the SDK's encoding, not necessarily the argument). Log-only: the
// variant is read solely by ShowError, which is swallowed, so not writing it changes nothing.
void err_variant_assign(CPU& c) {
    const uint64_t variant = c.x[0];
    const uint64_t result_ptr = c.x[1];
    uint32_t result = 0;
    if (result_ptr) {
        VmInfo v = vm_query(result_ptr);
        if (v.state != kMemFree) result = ld<uint32_t>(result_ptr);
    }
    log("net %s: ErrorResultVariant::operator= result=%#x (variant %llx), caller %s", who(), result,
        (unsigned long long)variant, describe(c.x[30]).c_str());
    // The moment the game gives up: dump every thread's chain. The online flow's stall leaves no trace of
    // its own (frames keep coming while it waits), so this is what says what it was waiting for when it
    // failed. One-shot: the first error of the process is the interesting one.
    static std::atomic<bool> dumped{false};
    if (!dumped.exchange(true)) {
        log("net: the game stored an error — guest thread dump at the moment of failure:");
        log_guest_threads();
    }
    c.x[0] = variant;  // returns ErrorResultVariant&
}

// The game imports ShowError(ErrorResultVariant const&) — NOT ShowError(Result) — so the registration for the Result
// overload above never matched an import and the REAL SDK ran: it launches the error applet over IPC (am:
// CreateLibraryApplet 0xe) and the process died inside hipc::SendSyncRequest. HLE the imported overload: hexdump the
// variant (its layout is not known yet — read it off the log), and return without launching anything, so the game
// survives the error path instead of crashing. The variant's constructor/operator= are NOT imported-from-SDK problems
// (pure struct code in the SDK, no IPC), so only ShowError is intercepted.
void err_show_error_variant(CPU& c) {
    log_hex("ErrorResultVariant", c.x[0], 16);
    log("net %s: err::ShowError(variant) swallowed — no error applet launched", who());
    ret_u32(c, 0);
}

// ---- nn::account: the network-service token-cache flow (the game's online-mode setup) ------------------------
// Entering the game's online mode runs an account setup. EnsureNetworkServiceAccountAvailable and
// GetNetworkServiceAccountId work through the acc:u0 emulation, but the next step —
// EnsureNetworkServiceAccountIdTokenCacheAsync — issues IManagerForApplication cmd 2, which this account
// service does not implement: the stub answered "success" with an empty output, the sdk's async state stayed
// null, and AsyncContext::GetSystemEvent dereferenced it (SIGSEGV at address 0). A real token cache belongs
// to a real Nintendo Account and there is none here, so HLE the async step from the game's imports: it
// completes "successfully" with an empty cache and a pre-signaled event, and the online setup can proceed to
// its connection stage.
void account_ensure_token_cache_async(CPU& c) {
    log("net %s: EnsureNetworkServiceAccountIdTokenCacheAsync -> 0 (no Nintendo Account here, empty cache), caller %s",
        who(), describe(c.x[30]).c_str());
    ret_u32(c, 0);
}

// GetSystemEvent fills the game's buffer and the game hands it to os::WaitSystemEvent right after, which
// dispatches on a type tag at +0x28. Tag 1 (InterProcessEventType) is the simple one: a mode byte at +0x10
// and the kernel handle at +0x14. Hand out a pre-signaled KEvent there, so the wait returns immediately —
// instead of dereferencing the null state the real flow would have built (the crash) or hanging on a handle
// that does not exist.
void account_get_system_event(CPU& c) {
    const uint64_t out = c.x[1];
    uint32_t h = 0;
    if (out) {
        VmInfo v = vm_query(out);
        if (v.state != kMemFree) {
            auto ev_state = std::make_shared<EventState>();
            ev_state->signaled = true;
            auto e = std::make_shared<KEvent>();
            e->state = ev_state;
            h = handle_add(e);
            st<uint8_t>(out + 0x10, 0);   // wait mode/hint
            st<uint32_t>(out + 0x14, h);  // kernel event handle
            st<uint8_t>(out + 0x28, 1);   // SystemEventType tag: InterProcessEventType
        } else {
            log("net %s: GetSystemEvent out pointer %llx unmapped", who(), (unsigned long long)out);
        }
    }
    log("net %s: AsyncContext::GetSystemEvent -> 0 (pre-signaled event %u), caller %s", who(), h,
        describe(c.x[30]).c_str());
    ret_u32(c, 0);
}

void account_get_result(CPU& c) {
    log("net %s: AsyncContext::GetResult -> 0, caller %s", who(), describe(c.x[30]).c_str());
    ret_u32(c, 0);
}

void account_load_token_cache(CPU& c) {
    // Feed the launcher's server session token into the account ID-token cache so the game puts it into
    // AuthenticationInfo.token (the private server verifies it against the SQLite session table).
    const char* tok = std::getenv("NX_NEX_TOKEN");
    size_t len = (tok && tok[0]) ? std::strlen(tok) : 0;
    if (c.x[0]) st<uint64_t>(c.x[0], uint64_t(len));
    if (len && c.x[1]) {
        VmInfo v = vm_query(c.x[1]);
        if (v.state != kMemFree) {
            size_t room = v.addr + v.size > c.x[1] ? size_t(v.addr + v.size - c.x[1]) : 0;
            size_t n = len < room ? len : room;
            if (n) std::memcpy(reinterpret_cast<void*>(c.x[1]), tok, n);
        }
    }
    log("net %s: LoadNetworkServiceAccountIdTokenCache -> %zu token byte(s), caller %s", who(), len,
        describe(c.x[30]).c_str());
    ret_u32(c, 0);
}

// os::WaitSystemEvent / DestroySystemEvent: el flujo de cuenta crea un evento (GetSystemEvent -> pre-signaled),
// espera en él (tag 1 = InterProcessEventType -> InterProcessEventImplByHorizon::Wait) y luego lo destruye. Un
// KEvent pre-señalizado no sirve ahí: ese camino espera en su propia condición interna y nunca se despierta. Como
// no hay un evento real que signalizar, HLEamos ambas: WaitSystemEvent retorna OK tras un pequeño sleep (evita
// que el sdk haga busy-polling infinito cuando no hay notificaciones; PopNotificationMessageEv), y DestroySystemEvent es un no-op.
void os_wait_system_event(CPU& c) {
    uint64_t lr = c.x[30];
    if (nx::audio_sound_thread_parked_wait()) {
        ret_u32(c, 0xEA01u);  // resumed: report timeout as the original stub did
        return;
    }
    // PopNotificationMessageEv está en sdk+3399b8. El SDK lo llama en loop esperando que
    // WaitSystemEvent bloquee. Detectamos por LR (evita describe() corrupto) y para ese
    // caller dormimos y retornamos success; el SDK procesa el "evento" y sale del loop.
    // Otros callers (flujo de cuenta) reciben timeout para no colgarse.
    bool is_pop_notification = (lr >= 0x4010000000ull + 0x3399b8 && lr < 0x4010000000ull + 0x340000);
    if (is_pop_notification) {
        if (nx::audio_pop_thread_parked_wait()) {
            ret_u32(c, 0);
            return;
        }
        log("net %s: os::WaitSystemEvent (PopNotification) -> 0 after 50ms, lr=%llx", who(), (unsigned long long)lr);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        ret_u32(c, 0);
    } else {
        // El hilo de audio (main+35a14) y otros llaman esto en bucle y reciben timeout casi siempre. Loguearlo cada
        // vez satura nx.log (miles de escrituras/s: E/envio y tapa el log real), asi que registramos 1 de cada 1024
        // con el acumulado. El retorno (timeout) no cambia: solo el ruido.
        static std::atomic<uint64_t> timeouts{0};
        uint64_t k = ++timeouts;
        if ((k & 0x3FF) == 1)
            log("net %s: os::WaitSystemEvent -> 0xEA01 (timeout), lr=%llx (x%llu en total)", who(),
                (unsigned long long)lr, (unsigned long long)k);
        ret_u32(c, 0xEA01u);
    }
}
void os_destroy_system_event(CPU& c) {
    log("net %s: os::DestroySystemEvent(type=%u) -> 0 (no-op), caller %s", who(),
        c.x[0] ? uint32_t(c.x[0]) : 0, describe(c.x[30]).c_str());
    ret_u32(c, 0);
}

// ---- nifm as seen from INSIDE the sdk -----------------------------------------------------------------------
// The game's online mode asks nn::account for its network-service account, and the sdk's first step there is
// account::detail::CheckInternetAvailability, which calls nifm::GetClientId + nifm::IsAnyInternetRequestAccepted
// through the sdk's OWN PLT stubs (the game never imports them, so an import-level HLE could never match). The
// real sdk code talked to the nonexistent nifm sysmodule, GetClientId came back 0, the check returned 0x767c and
// the game sat in its error loop (0x80680010 -> ShowError -> retry). The loader fills every module's GOT through
// hle_lookup, so registering these intercepts the sdk's internal calls too.
void nifm_get_client_id(CPU& c) {
    log("net %s: GetClientId -> 1 (fake), caller %s", who(), describe(c.x[30]).c_str());
    ret_u32(c, 1);  // odd on purpose: CheckInternetAvailability tests bit 0 of the result
}
void nifm_any_internet_accepted(CPU& c) {
    log("net %s: IsAnyInternetRequestAccepted(%u) -> true, caller %s", who(), uint32_t(c.x[0]),
        describe(c.x[30]).c_str());
    ret_bool(c, true);
}

// ---- registrations ----------------------------------------------------------------------------------------
NX_HLE("_ZN2nn4nifm10InitializeEv", nifm_ok);
NX_HLE("_ZN2nn4nifm20SubmitNetworkRequestEv", nifm_submit_request);
NX_HLE("_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", nifm_submit_request);
NX_HLE("_ZN2nn4nifm22IsNetworkRequestOnHoldEv", nifm_request_on_hold);
NX_HLE("_ZN2nn4nifm20CancelNetworkRequestEv", nifm_ok);
NX_HLE("_ZN2nn4nifm18IsNetworkAvailableEv", nifm_is_network_available);
NX_HLE("_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", nifm_error_result);
NX_HLE("_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", nifm_proxy_setting);
NX_HLE("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", nifm_primary_ip);
// Called from INSIDE the sdk (CheckInternetAvailability), not imported by the game: the loader still fills the
// sdk's GOT slots through hle_lookup, so these intercept the sdk's own PLT stubs.
NX_HLE("_ZN2nn4nifm11GetClientIdEv", nifm_get_client_id);
NX_HLE("_ZN2nn4nifm28IsAnyInternetRequestAcceptedENS0_8ClientIdE", nifm_any_internet_accepted);
// The account token-cache flow, HLE'd from the game's imports (see account_ensure_token_cache_async).
NX_HLE("_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE",
       account_ensure_token_cache_async);
NX_HLE("_ZN2nn7account12AsyncContext14GetSystemEventEPNS_2os11SystemEventE", account_get_system_event);
NX_HLE("_ZN2nn7account12AsyncContext9GetResultEv", account_get_result);
NX_HLE("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE", account_load_token_cache);
// os::WaitSystemEvent / DestroySystemEvent: el flujo de cuenta espera en el evento de GetSystemEvent (tag 1) y
// luego lo destruye. HLEados para no bloquear en un evento que no existe realmente.
NX_HLE("_ZN2nn2os15WaitSystemEventEPNS0_15SystemEventTypeE", os_wait_system_event);
NX_HLE("_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE", os_destroy_system_event);

NX_HLE("_ZN2nn6socket10InitializeERKNS0_6ConfigE", nifm_ok);
NX_HLE("_ZN2nn6socket6SocketENS0_6FamilyENS0_4TypeENS0_8ProtocolE", socket_socket);
NX_HLE("_ZN2nn6socket7ConnectEiPKNS0_8SockAddrEj", socket_connect);
NX_HLE("_ZN2nn6socket4BindEiPKNS0_8SockAddrEj", socket_bind);
NX_HLE("_ZN2nn6socket6ListenEii", socket_listen);
NX_HLE("_ZN2nn6socket6AcceptEiPNS0_8SockAddrEPj", socket_accept);
NX_HLE("_ZN2nn6socket4RecvEiPvmNS0_7MsgFlagE", socket_recv);
NX_HLE("_ZN2nn6socket4SendEiPKvmNS0_7MsgFlagE", socket_send);
NX_HLE("_ZN2nn6socket5CloseEi", socket_close);
NX_HLE("_ZN2nn6socket5FcntlEiNS0_12FcntlCommandEz", socket_fcntl);
NX_HLE("_ZN2nn6socket6SelectEiPNS0_5FdSetES2_S2_PNS0_7TimeValE", socket_select);
NX_HLE("_ZN2nn6socket8ShutdownEiNS0_14ShutdownMethodE", socket_shutdown);
NX_HLE("_ZN2nn6socket10GetSockOptEiNS0_5LevelENS0_6OptionEPvPj", socket_getsockopt);
NX_HLE("_ZN2nn6socket10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj", socket_setsockopt);
NX_HLE("_ZN2nn6socket12GetLastErrorEv", socket_getlasterror);
NX_HLE("_ZN2nn6socket11GetAddrInfoEPKcS2_PKNS0_8AddrInfoEPPS3_", socket_getaddrinfo);
NX_HLE("_ZN2nn6socket12FreeAddrInfoEPNS0_8AddrInfoE", socket_freeaddrinfo);
NX_HLE("_ZN2nn6socket9InetHtonlEj", socket_inet_htonl);
NX_HLE("_ZN2nn6socket9InetHtonsEt", socket_inet_htons);
// The POSIX-style set P4AU's nn::nex imports (verified in main's symbol table). Socket(int,int,int) and
// Recv/Send(int,...,int flags) share the functions above — same ABI, same descriptor table.
NX_HLE("_ZN2nn6socket6SocketEiii", socket_socket);
// Fcntl/Shutdown: the game imports the plain-int forms (FcntlEiiz, ShutdownEii), not the typed-enum ones —
// same ABI, same functions.
NX_HLE("_ZN2nn6socket5FcntlEiiz", socket_fcntl);
NX_HLE("_ZN2nn6socket8ShutdownEii", socket_shutdown);
NX_HLE("_ZN2nn6socket7ConnectEiPK8sockaddrj", socket_connect_posix);
NX_HLE("_ZN2nn6socket4BindEiPK8sockaddrj", socket_bind_posix);
NX_HLE("_ZN2nn6socket6AcceptEiP8sockaddrPj", socket_accept_posix);
NX_HLE("_ZN2nn6socket4RecvEiPvmi", socket_recv);
NX_HLE("_ZN2nn6socket4SendEiPKvmi", socket_send);
NX_HLE("_ZN2nn6socket8RecvFromEiPvmiP8sockaddrPj", socket_recvfrom);
NX_HLE("_ZN2nn6socket6SendToEiPKvmiPK8sockaddrj", socket_sendto);
NX_HLE("_ZN2nn6socket11GetSockNameEiP8sockaddrPj", socket_getsockname);
NX_HLE("_ZN2nn6socket11GetPeerNameEiP8sockaddrPj", socket_getpeername);
NX_HLE("_ZN2nn6socket6detail11GetPeerNameEiP8sockaddrPj", socket_getpeername);
NX_HLE("nnsocketGetPeerName", socket_getpeername);
NX_HLE("nnsocketGetSockName", socket_getsockname);
NX_HLE("_ZN2nn6socket10GetSockOptEiiiPvPj", socket_getsockopt_posix);
NX_HLE("_ZN2nn6socket10SetSockOptEiiiPKvj", socket_setsockopt_posix);
NX_HLE("_ZN2nn6socket12GetLastErrnoEv", socket_getlasterrno);
NX_HLE("_ZN2nn6socket4PollEP6pollfdmi", socket_poll);
NX_HLE("_ZN2nn6socket11GetAddrInfoEPKcS2_PK8addrinfoPPS3_", socket_getaddrinfo_posix);
NX_HLE("_ZN2nn6socket12FreeAddrInfoEP8addrinfo", socket_freeaddrinfo_posix);
NX_HLE("_ZN2nn6socket8InetAtonEPKcPNS0_6InAddrE", socket_inet_aton);
NX_HLE("_ZN2nn6socket8InetNtoaE7in_addr", socket_inet_ntoa);
NX_HLE("_ZN2nn6socket8InetNtopEiPKvPcj", socket_inet_ntop);
NX_HLE("_ZN2nn6socket8InetPtonEiPKcPv", socket_inet_pton);
NX_HLE("_ZN2nn6socket9InetNtohlEj", socket_inet_ntohl);
NX_HLE("_ZN2nn6socket9InetNtohsEt", socket_inet_ntohs);
NX_HLE("_ZN2nn6socket10InitializeEPvmmi", socket_initialize_misc);
NX_HLE("_ZN2nn6socket8FinalizeEv", socket_finalize);
NX_HLE("_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_", nsd_resolve);
NX_HLE("_ZN2nn3err9ShowErrorENS_6ResultE", err_show_error);
// The overload the game ACTUALLY imports (verified in its NSO symbol table): the Result one above matches nothing.
NX_HLE("_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE", err_show_error_variant);
// Log the Result the game's netcode stores as its pending error (see err_variant_assign).
NX_HLE("_ZN2nn3err18ErrorResultVariantaSERKNS_6ResultE", err_variant_assign);

// The ssl service (svc_ssl.cpp) reads/writes the connected socket by the guest descriptor the game gave
// nn::socket; both live in the runtime process, so the descriptor table here is the bridge.
int net_guest_socket_host_fd(int guest_fd) { return host_fd(guest_fd); }

namespace ost {
// Custom OST side channel: send on the same host UDP socket the game uses so the packet shares its NAT mapping.
bool net_send_from_guest(int gfd, uint32_t ip_be, uint16_t port_be, bool connected, const void* data, size_t len) {
    std::lock_guard send_lk(g_send_mtx);
    const int h = host_fd(gfd);
    if (h < 0 || !data || !len) return false;
    int r;
    if (connected) {
        r = (int)::send(h, static_cast<const char*>(data), int(len), 0);
    } else {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = ip_be;
        to.sin_port = port_be;
        r = (int)::sendto(h, static_cast<const char*>(data), int(len), 0, (const sockaddr*)&to, sizeof to);
    }
    return r == int(len);
}
}  // namespace ost

}  // namespace nx