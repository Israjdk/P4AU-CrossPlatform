// Minimal POSIX-socket compatibility layer for the Windows host (clang-cl/MSVC).
//
// The network HLE files (hle_net.cpp, svc_ssl.cpp, svc_bsd.cpp) were written against the BSD/POSIX socket API.
// On Windows Winsock provides the same sockets with different headers, error reporting and a few missing pieces
// (poll, non-blocking fcntl/ioctl, MSG_DONTWAIT, inet_pton/ntop names). These inline wrappers keep those files
// unchanged while mapping each call to Winsock and translating WSA errors into errno.
#pragma once

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>

#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdint.h>
#include <vector>

#ifndef EWOULDBLOCK
#define EWOULDBLOCK EAGAIN
#endif
#ifndef EINPROGRESS
#define EINPROGRESS 115
#endif
#ifndef ENOTSOCK
#define ENOTSOCK 88
#endif
#ifndef EAFNOSUPPORT
#define EAFNOSUPPORT 97
#endif
#ifndef ENOPROTOOPT
#define ENOPROTOOPT 92
#endif
#ifndef ECONNRESET
#define ECONNRESET 104
#endif
#ifndef ECONNREFUSED
#define ECONNREFUSED 111
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif
#ifndef ENOTCONN
#define ENOTCONN 107
#endif
#ifndef EADDRINUSE
#define EADDRINUSE 98
#endif
#ifndef EINTR
#define EINTR 4
#endif
#ifndef EPIPE
#define EPIPE 32
#endif
#ifndef EMSGSIZE
#define EMSGSIZE 90
#endif
#ifndef EFAULT
#define EFAULT 14
#endif
#ifndef EINVAL
#error "errno.h must define EINVAL"
#endif

typedef intptr_t ssize_t;
typedef int socklen_t;

// Our own send/recv flag bits (the wrappers strip them before calling Winsock).
#undef MSG_WAITALL
#undef MSG_DONTWAIT
#ifndef MSG_NOSIGNAL
#endif
#define MSG_WAITALL 0x100
#define MSG_DONTWAIT 0x200
#define MSG_NOSIGNAL 0x400  // ignored on Winsock
#ifndef MSG_PEEK
#define MSG_PEEK 0x2
#endif

#ifndef SO_REUSEPORT
#define SO_REUSEPORT SO_REUSEADDR
#endif
#ifndef SO_RCVLOWAT
#define SO_RCVLOWAT 0x1004
#endif
#ifndef SO_SNDLOWAT
#define SO_SNDLOWAT 0x1003
#endif
#ifndef FIONREAD
#define FIONREAD 0x4004667F
#endif
#ifndef F_GETFL
#define F_GETFL 3
#endif
#ifndef F_SETFL
#define F_SETFL 4
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x800
#endif

// Our pollfd layout matches the guest/POSIX one (int fd; short events; short revents = 8 bytes).
struct nx_pollfd {
    int fd;
    short events;
    short revents;
};
#define POLLIN 0x0001
#define POLLPRI 0x0002
#define POLLOUT 0x0004
#define POLLERR 0x0008
#define POLLHUP 0x0010
#define POLLNVAL 0x0020
#define pollfd nx_pollfd

inline void nx_wsa_init() {
    static const bool init = [] {
        WSADATA w{};
        WSAStartup(MAKEWORD(2, 2), &w);
        return true;
    }();
    (void)init;
}

inline void nx_set_errno_from_wsa() {
    int e = WSAGetLastError();
    switch (e) {
        case WSAEWOULDBLOCK: errno = EWOULDBLOCK; break;
        case WSAEINPROGRESS: errno = EINPROGRESS; break;
        case WSAENOTSOCK: errno = ENOTSOCK; break;
        case WSAEAFNOSUPPORT: errno = EAFNOSUPPORT; break;
        case WSAENOPROTOOPT: errno = ENOPROTOOPT; break;
        case WSAEFAULT: errno = EFAULT; break;
        case WSAEINVAL: errno = EINVAL; break;
        case WSAECONNRESET: errno = ECONNRESET; break;
        case WSAECONNREFUSED: errno = ECONNREFUSED; break;
        case WSAETIMEDOUT: errno = ETIMEDOUT; break;
        case WSAENOTCONN: errno = ENOTCONN; break;
        case WSAEADDRINUSE: errno = EADDRINUSE; break;
        case WSAEMSGSIZE: errno = EMSGSIZE; break;
        case WSAEINTR: errno = EINTR; break;
        default: errno = e; break;
    }
}

inline int nx_socket(int af, int type, int proto) {
    nx_wsa_init();
    SOCKET s = ::socket(af, type, proto);
    if (s == INVALID_SOCKET) { nx_set_errno_from_wsa(); return -1; }
    return static_cast<int>(static_cast<intptr_t>(s));
}

inline int nx_connect(int fd, const struct sockaddr* name, int namelen) {
    nx_wsa_init();
    if (::connect(static_cast<SOCKET>(static_cast<intptr_t>(fd)), name, namelen) == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS) errno = EINPROGRESS;
        else nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_bind(int fd, const struct sockaddr* name, int namelen) {
    nx_wsa_init();
    if (::bind(static_cast<SOCKET>(static_cast<intptr_t>(fd)), name, namelen) == SOCKET_ERROR) {
        nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_listen(int fd, int backlog) {
    if (::listen(static_cast<SOCKET>(static_cast<intptr_t>(fd)), backlog) == SOCKET_ERROR) {
        nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_accept(int fd, struct sockaddr* addr, socklen_t* len) {
    SOCKET s = ::accept(static_cast<SOCKET>(static_cast<intptr_t>(fd)), addr, reinterpret_cast<int*>(len));
    if (s == INVALID_SOCKET) { nx_set_errno_from_wsa(); return -1; }
    return static_cast<int>(static_cast<intptr_t>(s));
}

inline int nx_wait_fd(int fd, bool writable) {
    SOCKET s = static_cast<SOCKET>(static_cast<intptr_t>(fd));
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s, &set);
    timeval tv{0, 0};
    int r = ::select(0, writable ? nullptr : &set, writable ? &set : nullptr, nullptr, &tv);
    if (r < 0) { nx_set_errno_from_wsa(); return -1; }
    return r;
}

inline int nx_send(int fd, const void* buf, size_t len, int flags) {
    bool dontwait = (flags & MSG_DONTWAIT) != 0;
    int wflags = flags & (MSG_OOB | MSG_DONTROUTE);
    if (dontwait) {
        int wr = nx_wait_fd(fd, true);
        if (wr <= 0) { if (wr == 0) errno = EAGAIN; return -1; }
    }
    int r = ::send(static_cast<SOCKET>(static_cast<intptr_t>(fd)), static_cast<const char*>(buf),
                   static_cast<int>(len), wflags);
    if (r == SOCKET_ERROR) { nx_set_errno_from_wsa(); return -1; }
    return r;
}

inline int nx_recv(int fd, void* buf, size_t len, int flags) {
    bool dontwait = (flags & MSG_DONTWAIT) != 0;
    int wflags = flags & (MSG_OOB | MSG_PEEK | MSG_DONTROUTE);
    if (dontwait) {
        int wr = nx_wait_fd(fd, false);
        if (wr <= 0) { if (wr == 0) errno = EAGAIN; return -1; }
    }
    int r = ::recv(static_cast<SOCKET>(static_cast<intptr_t>(fd)), static_cast<char*>(buf),
                   static_cast<int>(len), wflags);
    if (r == SOCKET_ERROR) { nx_set_errno_from_wsa(); return -1; }
    return r;
}

inline int nx_sendto(int fd, const void* buf, size_t len, int flags, const struct sockaddr* to, int tolen) {
    (void)flags;
    int r = ::sendto(static_cast<SOCKET>(static_cast<intptr_t>(fd)), static_cast<const char*>(buf),
                     static_cast<int>(len), 0, to, tolen);
    if (r == SOCKET_ERROR) { nx_set_errno_from_wsa(); return -1; }
    return r;
}

inline int nx_recvfrom(int fd, void* buf, size_t len, int flags, struct sockaddr* from, socklen_t* fromlen) {
    bool dontwait = (flags & MSG_DONTWAIT) != 0;
    int wflags = flags & (MSG_OOB | MSG_PEEK | MSG_DONTROUTE);
    if (dontwait) {
        int wr = nx_wait_fd(fd, false);
        if (wr <= 0) { if (wr == 0) errno = EAGAIN; return -1; }
    }
    int r = ::recvfrom(static_cast<SOCKET>(static_cast<intptr_t>(fd)), static_cast<char*>(buf),
                       static_cast<int>(len), wflags, from, reinterpret_cast<int*>(fromlen));
    if (r == SOCKET_ERROR) { nx_set_errno_from_wsa(); return -1; }
    return r;
}

inline int nx_shutdown(int fd, int how) {
    if (::shutdown(static_cast<SOCKET>(static_cast<intptr_t>(fd)), how) == SOCKET_ERROR) {
        nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_close(int fd) {
    if (::closesocket(static_cast<SOCKET>(static_cast<intptr_t>(fd))) == SOCKET_ERROR) {
        nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_getsockname(int fd, struct sockaddr* name, socklen_t* namelen) {
    if (::getsockname(static_cast<SOCKET>(static_cast<intptr_t>(fd)), name, reinterpret_cast<int*>(namelen)) == SOCKET_ERROR) {
        nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_getpeername(int fd, struct sockaddr* name, socklen_t* namelen) {
    if (::getpeername(static_cast<SOCKET>(static_cast<intptr_t>(fd)), name, reinterpret_cast<int*>(namelen)) == SOCKET_ERROR) {
        nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_getsockopt(int fd, int level, int opt, void* val, socklen_t* len) {
    if (::getsockopt(static_cast<SOCKET>(static_cast<intptr_t>(fd)), level, opt, static_cast<char*>(val),
                     reinterpret_cast<int*>(len)) == SOCKET_ERROR) {
        nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_setsockopt(int fd, int level, int opt, const void* val, socklen_t len) {
    if (::setsockopt(static_cast<SOCKET>(static_cast<intptr_t>(fd)), level, opt,
                     static_cast<const char*>(val), static_cast<int>(len)) == SOCKET_ERROR) {
        nx_set_errno_from_wsa();
        return -1;
    }
    return 0;
}

inline int nx_poll(struct nx_pollfd* fds, size_t nfds, int timeout) {
    nx_wsa_init();
    if (!fds || nfds == 0) {
        if (timeout > 0) Sleep(static_cast<DWORD>(timeout));
        return 0;
    }
    std::vector<WSAPOLLFD> wfds(nfds);
    std::vector<size_t> index;
    for (size_t i = 0; i < nfds; i++) {
        fds[i].revents = 0;
        wfds[i].fd = INVALID_SOCKET;
        wfds[i].events = 0;
        wfds[i].revents = 0;
        if (fds[i].fd < 0) continue;
        index.push_back(i);
        wfds[i].fd = static_cast<SOCKET>(static_cast<intptr_t>(fds[i].fd));
        if (fds[i].events & POLLIN) wfds[i].events |= POLLRDNORM;
        if (fds[i].events & POLLPRI) wfds[i].events |= POLLPRI;
        if (fds[i].events & POLLOUT) wfds[i].events |= POLLWRNORM;
    }
    if (index.empty()) {
        if (timeout > 0) Sleep(static_cast<DWORD>(timeout));
        return 0;
    }
    int r = WSAPoll(wfds.data(), static_cast<ULONG>(nfds), timeout);
    if (r == SOCKET_ERROR) { nx_set_errno_from_wsa(); return -1; }
    int ready = 0;
    for (size_t i : index) {
        short rev = 0;
        if (wfds[i].revents & (POLLRDNORM | POLLRDBAND)) rev |= POLLIN;
        if (wfds[i].revents & POLLPRI) rev |= POLLPRI;
        if (wfds[i].revents & POLLWRNORM) rev |= POLLOUT;
        if (wfds[i].revents & POLLERR) rev |= POLLERR;
        if (wfds[i].revents & POLLHUP) rev |= POLLHUP;
        if (wfds[i].revents & POLLNVAL) rev |= POLLNVAL;
        fds[i].revents = rev;
        if (rev) ready++;
    }
    return ready;
}

inline int nx_fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    int arg = va_arg(ap, int);
    va_end(ap);
    if (cmd == F_SETFL) {
        u_long mode = (arg & O_NONBLOCK) ? 1 : 0;
        if (ioctlsocket(static_cast<SOCKET>(static_cast<intptr_t>(fd)), FIONBIO, &mode) == SOCKET_ERROR) {
            nx_set_errno_from_wsa();
            return -1;
        }
    }
    return 0;
}

inline int nx_ioctl(int fd, long cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    void* arg = va_arg(ap, void*);
    va_end(ap);
    if (cmd == FIONREAD) {
        u_long avail = 0;
        if (ioctlsocket(static_cast<SOCKET>(static_cast<intptr_t>(fd)), FIONREAD, &avail) == SOCKET_ERROR) {
            nx_set_errno_from_wsa();
            return -1;
        }
        if (arg) *static_cast<int*>(arg) = static_cast<int>(avail);
        return 0;
    }
    return 0;
}

inline int nx_inet_pton(int af, const char* src, void* dst) {
    nx_wsa_init();
    if (af != AF_INET && af != AF_INET6) { errno = EAFNOSUPPORT; return -1; }
    int r = InetPtonA(af, src, dst);
    if (r != 1) { return r == 0 ? 0 : -1; }
    return 1;
}

inline const char* nx_inet_ntop(int af, const void* src, char* dst, size_t size) {
    nx_wsa_init();
    if (af != AF_INET && af != AF_INET6) { errno = EAFNOSUPPORT; return nullptr; }
    if (!InetNtopA(af, src, dst, static_cast<DWORD>(size))) { nx_set_errno_from_wsa(); return nullptr; }
    return dst;
}

inline int nx_getaddrinfo(const char* node, const char* service, const struct addrinfo* hints, struct addrinfo** res) {
    nx_wsa_init();
    return ::getaddrinfo(node, service, hints, res);
}

inline void nx_freeaddrinfo(struct addrinfo* res) {
    if (res) ::freeaddrinfo(res);
}

inline const char* nx_gai_strerror(int code) {
    switch (code) {
        case 0: return "success";
        case WSAHOST_NOT_FOUND: return "Host not found";
        case WSATRY_AGAIN: return "Try again";
        case WSANO_RECOVERY: return "Non-recoverable error";
        case WSANO_DATA: return "No data";
        case WSAEAFNOSUPPORT: return "Address family not supported";
        default: return "getaddrinfo failed";
    }
}

inline char* nx_strdup(const char* s) { return _strdup(s ? s : ""); }
inline size_t nx_strnlen(const char* s, size_t max) {
    size_t n = 0;
    if (!s) return 0;
    while (n < max && s[n]) n++;
    return n;
}

// Map the POSIX names used by the HLE files to the wrappers above.
#define socket nx_socket
#define connect nx_connect
#define bind nx_bind
#define listen nx_listen
#define accept nx_accept
#define send nx_send
#define recv nx_recv
#define sendto nx_sendto
#define recvfrom nx_recvfrom
#define shutdown nx_shutdown
#define close nx_close
#define getsockname nx_getsockname
#define getpeername nx_getpeername
#define getsockopt nx_getsockopt
#define setsockopt nx_setsockopt
#define poll nx_poll
#define fcntl nx_fcntl
#define ioctl nx_ioctl
#define inet_pton nx_inet_pton
#define inet_ntop nx_inet_ntop
#define getaddrinfo nx_getaddrinfo
#define freeaddrinfo nx_freeaddrinfo
#define gai_strerror nx_gai_strerror
#define strdup nx_strdup
#define strnlen nx_strnlen

#endif  // _WIN32
