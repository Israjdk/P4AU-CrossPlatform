// ssl — the Switch's TLS sysmodule (ISslService / ISslContext / ISslConnection), HLE'd as a
// fake "plaintext TLS" for the private server.
//
// WHY: the game's online (nn::nex) talks HTTPS through curl, and this build's curl uses nn::ssl as its TLS
// backend (the sdk carries the whole client: nnsslContextCreate/ConnectionCreate/DoHandshake/Read/Write,
// ISslContext/ISslConnection CMIF proxies). On hardware the sysmodule does the handshake; the official
// servers are gone and the private server controls both ends, so no real crypto is needed anywhere: this
// service accepts the connection, reports the handshake as done, and turns ISslConnection::Read/Write into
// plain recv/send on the nn::socket descriptor the game registered with SetSocketDescriptor.
//
// Command numbers/layouts were read off the sdk's CMIF proxy calls in the 2026-12-24 captures (the generic
// Service::handle logs every unimplemented command with its input and caller chain):
//   ISslService:    5 Initialize, 0 CreateContext
//   ISslContext:    0 SetOption, 1 GetOption, 2 CreateConnection, 3 GetConnectionCount, 4..9 PKI/CRL import
//   ISslConnection: 0 SetSocketDescriptor, 1 SetHostName, 2 SetVerifyOption, 3 SetIoMode, 4 GetSocketDescriptor,
//                   5 GetHostName, 6 GetVerifyOption, 7 GetIoMode, 8 DoHandshake, 9 DoHandshakeGetServerCert,
//                   10 Read, 11 Write, 12 Pending, 13 Peek, 14 Poll, 15 GetVerifyCertError,
//                   16 GetNeededServerCertBufferSize, 17 SetSessionCacheMode, 18 GetSessionCacheMode,
//                   22 SetOption, 26 SetNextAlpnProto, 27 GetNextAlpnProto.
#ifdef _WIN32
#include "win_sock_compat.h"
#endif
#include "ipc.h"
#include "net_bridge.h"
#include "netplay/rewind.h"
#include "platform.h"

#include <nx/runtime.h>

#ifndef _WIN32
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

namespace nx {

namespace {

std::atomic<int> g_init_calls{0};
// nn::ssl ResultWouldBlock: module SSLSrv (123) in the low 9 bits, description 204 shifted left 9 = 0x1987B
// (the game compares Read/Write/Peek results against exactly this value: main+39172c computes 0x987B|0x10000).
constexpr uint32_t kSslWouldBlock = (204u << 9) | 123u;  // 0x1987B

// start_thread takes a plain function pointer: the seconds travel in the argument.
void dump_threads_after(void* arg) {
    const int seconds = int(std::intptr_t(arg));
    // Sleep in small steps so the dump happens `seconds` after the call on every host.
    for (int i = 0; i < seconds * 10; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    log("ssl: guest thread dump %d s after ISslService::Initialize (the online flow's wait):", seconds);
    log_guest_threads();
}

// Pick the first input/output guest buffer of a CMIF call (InBuffer can arrive as A or X, OutBuffer as B or C).
Buffer pick_in(const IpcCtx& c) {
    for (const auto& b : c.a)
        if (b.addr && b.size) return b;
    for (const auto& b : c.x)
        if (b.addr && b.size) return b;
    return {};
}
Buffer pick_out(const IpcCtx& c) {
    for (const auto& b : c.b)
        if (b.addr) return b;
    for (const auto& b : c.c)
        if (b.addr) return b;
    return {};
}

void log_io(const char* dir, int guest_fd, const void* data, size_t n) {
    static std::atomic<int> calls{0};
    const int k = ++calls;
    if (!n) return;
    if (k > 64 && (k & 0x3F) != 1) return;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t show = n < 96 ? n : 96;
    char hex[97 * 3 + 1] = {};
    char asc[97] = {};
    int o = 0;
    for (size_t i = 0; i < show; i++) {
        o += std::snprintf(hex + o, sizeof hex - o, "%02x ", p[i]);
        asc[i] = (p[i] >= 32 && p[i] < 127) ? char(p[i]) : '.';
    }
    asc[show] = 0;
    log("ssl: %s fd=%d %zuB: %s |%s|", dir, guest_fd, n, hex, asc);
}

struct SslConnState {
    int guest_fd = -1;
    std::string hostname;
    int verify_option = 0;
    int io_mode = 0;
    int session_cache = 0;
    bool handshake_done = false;
};

std::shared_ptr<Service> make_ssl_connection() {
    auto st = std::make_shared<SslConnState>();
    auto conn = std::make_shared<Service>("ISslConnection");

    auto host = [st]() { return st->guest_fd >= 0 ? net_guest_socket_host_fd(st->guest_fd) : -1; };

    // 0 SetSocketDescriptor(int fd) -> out int (the descriptor we keep; the wrapper stores it).
    conn->cmds[0] = [st](IpcCtx& c) {
        st->guest_fd = c.arg<int32_t>(0);
        const int h = net_guest_socket_host_fd(st->guest_fd);
        log("ssl: ISslConnection::SetSocketDescriptor(fd=%d, host=%d)", st->guest_fd, h);
        c.push<int32_t>(st->guest_fd);
        return 0u;
    };
    // 1 SetHostName(InBuffer) -> ok.
    conn->cmds[1] = [st](IpcCtx& c) {
        const Buffer in = pick_in(c);
        if (in.addr && in.size) {
            const char* p = reinterpret_cast<const char*>(in.addr);
            st->hostname.assign(p, strnlen(p, in.size));
        }
        log("ssl: ISslConnection::SetHostName(\"%s\") -> ok", st->hostname.c_str());
        return 0u;
    };
    // 2 SetVerifyOption(VerifyOption) -> ok; 3 SetIoMode(IoMode) -> ok.
    conn->cmds[2] = [st](IpcCtx& c) {
        st->verify_option = c.arg<int32_t>(0);
        return 0u;
    };
    conn->cmds[3] = [st](IpcCtx& c) {
        st->io_mode = c.arg<int32_t>(0);
        return 0u;
    };
    // 4 GetSocketDescriptor() -> out int.
    conn->cmds[4] = [st](IpcCtx& c) {
        c.push<int32_t>(st->guest_fd);
        return 0u;
    };
    // 5 GetHostName(OutBuffer, Out<u32>) -> length.
    conn->cmds[5] = [st](IpcCtx& c) {
        const Buffer out = pick_out(c);
        const uint32_t n = uint32_t(st->hostname.size());
        if (out.addr && out.size >= n && n)
            std::memcpy(reinterpret_cast<void*>(out.addr), st->hostname.data(), n);
        c.push<uint32_t>(n);
        return 0u;
    };
    conn->cmds[6] = [st](IpcCtx& c) { c.push<int32_t>(st->verify_option); return 0u; };
    conn->cmds[7] = [st](IpcCtx& c) { c.push<int32_t>(st->io_mode); return 0u; };
    // 8 DoHandshake() -> ok (plaintext TLS: no crypto, handshake is immediately done).
    conn->cmds[8] = [st](IpcCtx&) {
        st->handshake_done = true;
        log("ssl: ISslConnection::DoHandshake -> ok");
        return 0u;
    };
    // 9 DoHandshakeGetServerCert(Out<u32>, Out<u32>, OutBuffer) -> no server cert.
    conn->cmds[9] = [st](IpcCtx& c) {
        st->handshake_done = true;
        log("ssl: ISslConnection::DoHandshakeGetServerCert -> ok (no cert, plaintext)");
        c.push<uint32_t>(0);
        c.push<uint32_t>(0);
        return 0u;
    };
    // 10 Read(Out<u32>, OutBuffer): non-blocking recv; no bytes yet -> ResultWouldBlock (0xF6CC). Returning
    // success with 0 bytes means EOF: the WebSocket driver closed the connection right after the SYN/ACK.
    conn->cmds[10] = [st, host](IpcCtx& c) {
        Buffer out = pick_out(c);
        const int h = host();
        size_t cap = out.addr ? out.size : 0;
        ssize_t n = -1;
        if (h >= 0 && cap > 0) {
            nx::rollback::prepare_host_write(out.addr, cap);  // kernel recv writes straight into guest pages
            n = ::recv(h, reinterpret_cast<void*>(out.addr), cap, MSG_DONTWAIT);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                static int logged = 0;
                if (logged++ < 4) log("ssl: Read fd=%d cap=%zu -> WouldBlock", st->guest_fd, cap);
                c.push<uint32_t>(0);
                return kSslWouldBlock;
            }
            if (n > 0) log_io("RX", st->guest_fd, reinterpret_cast<const void*>(out.addr), size_t(n));
        }
        static int logged_ok = 0;
        if (logged_ok++ < 8) log("ssl: Read fd=%d cap=%zu -> %zd", st->guest_fd, cap, n);
        c.push<uint32_t>(n > 0 ? uint32_t(n) : 0);
        return 0u;
    };
    // 11 Write(Out<u32>, InBuffer): send the plaintext bytes to the peer socket.
    conn->cmds[11] = [st, host](IpcCtx& c) {
        const Buffer in = pick_in(c);
        const int h = host();
        ssize_t n = -1;
        if (h >= 0 && in.addr && in.size) {
            n = ::send(h, reinterpret_cast<const void*>(in.addr), in.size, MSG_NOSIGNAL);
            if (n >= 0) {
                log_io("TX", st->guest_fd, reinterpret_cast<const void*>(in.addr), size_t(n));
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                c.push<uint32_t>(0);
                return kSslWouldBlock;
            } else {
                log("ssl: Write fd=%d host=%d send failed: %s", st->guest_fd, h, std::strerror(errno));
            }
        }
        c.push<uint32_t>(n > 0 ? uint32_t(n) : 0);
        return 0u;
    };
    // 12 Pending() -> out int: bytes waiting on the socket.
    conn->cmds[12] = [st, host](IpcCtx& c) {
        const int h = host();
        int avail = 0;
        if (h >= 0 && ::ioctl(h, FIONREAD, &avail) < 0) avail = 0;
        static int logged = 0;
        if (logged++ < 8) log("ssl: Pending fd=%d -> %d", st->guest_fd, avail);
        c.push<int32_t>(avail);
        return 0u;
    };
    // 13 Peek(Out<u32>, OutBuffer): recv without consuming; WouldBlock when there is nothing to peek.
    conn->cmds[13] = [st, host](IpcCtx& c) {
        const Buffer out = pick_out(c);
        const int h = host();
        ssize_t n = -1;
        if (h >= 0 && out.addr && out.size) {
            nx::rollback::prepare_host_write(out.addr, out.size);  // kernel recv writes straight into guest pages
            n = ::recv(h, reinterpret_cast<void*>(out.addr), out.size, MSG_PEEK | MSG_DONTWAIT);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                static int logged = 0;
                if (logged++ < 4) log("ssl: Peek fd=%d cap=%zu -> WouldBlock", st->guest_fd, out.size);
                c.push<uint32_t>(0);
                return kSslWouldBlock;
            }
        }
        static int logged_ok = 0;
        if (logged_ok++ < 8) log("ssl: Peek fd=%d cap=%zu -> %zd", st->guest_fd, out.size, n);
        c.push<uint32_t>(n > 0 ? uint32_t(n) : 0);
        return 0u;
    };
    // 14 Poll(Out<PollEvent>, PollEvent, u32 timeout): map to host poll; PollEvent bits mirror the usual
    // readable=1 / writable=4 flags (seen in the game's I/O loop).
    conn->cmds[14] = [st, host](IpcCtx& c) {
        const uint32_t want = c.arg<uint32_t>(0);
        const uint32_t timeout = c.arg<uint32_t>(4);
        const int h = host();
        pollfd pfd{h, short(POLLIN | POLLOUT), 0};
        int r = h >= 0 ? ::poll(&pfd, 1, int(timeout)) : 0;
        uint32_t got = 0;
        if (r > 0) {
            if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) got |= 1;
            if (pfd.revents & POLLOUT) got |= 4;
            got &= (want ? want : 5);
        }
        static int logged = 0;
        if (logged++ < 8) log("ssl: Poll fd=%d want=%#x timeout=%u -> %#x", st->guest_fd, want, timeout, got);
        c.push<uint32_t>(got);
        return 0u;
    };
    // 15 GetVerifyCertError() -> out int (none).
    conn->cmds[15] = [](IpcCtx& c) { c.push<int32_t>(0); return 0u; };
    // 16 GetNeededServerCertBufferSize() -> out u32 (0: none needed).
    conn->cmds[16] = [](IpcCtx& c) { c.push<uint32_t>(0); return 0u; };
    // 17 SetSessionCacheMode / 18 GetSessionCacheMode.
    conn->cmds[17] = [st](IpcCtx& c) { st->session_cache = c.arg<int32_t>(0); return 0u; };
    conn->cmds[18] = [st](IpcCtx& c) { c.push<int32_t>(st->session_cache); return 0u; };
    // 22 SetOption(OptionType, bool) -> ok.
    conn->cmds[22] = [](IpcCtx& c) {
        static int logged = 0;
        if (logged++ < 8) log("ssl: ISslConnection::SetOption(type=%u, value=%u)",
                              c.arg<uint32_t>(0), uint32_t(c.arg<uint8_t>(4)));
        return 0u;
    };
    // 26 SetNextAlpnProto(InBuffer) -> ok; 27 GetNextAlpnProto(Out<state>, OutBuffer, Out<u32>) -> none.
    conn->cmds[26] = [](IpcCtx&) { return 0u; };
    conn->cmds[27] = [](IpcCtx& c) {
        c.push<uint32_t>(0);  // AlpnProtoState: none
        c.push<uint32_t>(0);  // length 0
        return 0u;
    };
    return conn;
}

std::shared_ptr<Service> make_ssl_context() {
    auto ctx = std::make_shared<Service>("ISslContext");
    // 0 SetOption(ContextOption, int) -> ok (context options only affect real TLS; ignore them).
    ctx->cmds[0] = [](IpcCtx& c) {
        log("ssl: ISslContext::SetOption(%d, %d) -> ok", c.arg<int32_t>(0), c.arg<int32_t>(4));
        return 0u;
    };
    // 1 GetOption(ContextOption) -> out int (0 = default).
    ctx->cmds[1] = [](IpcCtx& c) {
        c.push<int32_t>(0);
        return 0u;
    };
    // 2 CreateConnection() -> ISslConnection.
    ctx->cmds[2] = [](IpcCtx& c) {
        log("ssl: ISslContext::CreateConnection -> new connection");
        c.push_object(make_ssl_connection());
        return 0u;
    };
    // 3 GetConnectionCount() -> out u32.
    ctx->cmds[3] = [](IpcCtx& c) {
        c.push<uint32_t>(0);
        return 0u;
    };
    // Certificate/CRL import commands: report "handled" ids / removals so a client that uploads one keeps going.
    ctx->cmds[4] = [](IpcCtx& c) { c.push<uint64_t>(1); return 0u; };  // ImportServerPki
    ctx->cmds[5] = [](IpcCtx& c) { c.push<uint64_t>(2); return 0u; };  // ImportClientPki
    ctx->cmds[6] = [](IpcCtx&) { return 0u; };                          // RemoveServerPki
    ctx->cmds[7] = [](IpcCtx&) { return 0u; };                          // RemoveClientPki
    ctx->cmds[8] = [](IpcCtx& c) { c.push<uint64_t>(3); return 0u; };  // ImportCrl
    ctx->cmds[9] = [](IpcCtx&) { return 0u; };                          // RemoveCrl
    return ctx;
}

std::shared_ptr<Service> make_ssl() {
    auto s = std::make_shared<Service>("ssl");
    // 5 ISslService::Initialize(version) -> ok. The dumps catch the flow while it (still) waits afterwards.
    s->cmds[5] = [](IpcCtx&) {
        const int n = ++g_init_calls;
        log("ssl: ISslService::Initialize -> 0 (call %d)", n);
        if (n <= 2) {
            plat::start_thread(dump_threads_after, reinterpret_cast<void*>(std::intptr_t(8)), 1ull << 20);
            plat::start_thread(dump_threads_after, reinterpret_cast<void*>(std::intptr_t(25)), 1ull << 20);
        }
        return 0u;
    };
    // 0 ISslService::CreateContext(Out<SharedPointer<ISslContext>>, SslVersion, pid?) -> context object.
    s->cmds[0] = [](IpcCtx& c) {
        log("ssl: ISslService::CreateContext in(%zu) -> new context", c.in_size);
        c.push_object(make_ssl_context());
        return 0u;
    };
    return s;
}

ServiceRegistrar reg_ssl("ssl", make_ssl);

}  // namespace

}  // namespace nx
