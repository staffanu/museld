// SPDX-License-Identifier: GPL-3.0-or-later
//
// Small socket helpers shared by the transmitter and the receiver.

#pragma once

#ifdef _WIN32
// winsock2.h must be included before any windows.h; it pulls the latter in.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <cstring>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ethadc {

// The socket API is BSD sockets on POSIX and Winsock on Windows: the same calls
// with a few spelling differences -- the handle type, how a socket is closed,
// and where the last error lives.  The shims below name those over so the socket
// code reads the same on both; the option-value void*/char* difference is taken
// care of at the call with a char* cast, which both accept.
#ifdef _WIN32
using socket_t = SOCKET;
inline constexpr socket_t kInvalidSocket = INVALID_SOCKET;
inline int close_socket(socket_t s) { return ::closesocket(s); }
inline int last_socket_error() { return WSAGetLastError(); }

// Winsock needs process-wide init before the first socket call and teardown
// after the last.  A function-local static does both once, lazily and thread
// safely, and lives until exit -- simpler than refcounting, at the cost of the
// socket library staying loaded while idle.
inline void ensure_sockets() {
    static const struct WsaGuard {
        WsaGuard() {
            WSADATA d;
            const int err = WSAStartup(MAKEWORD(2, 2), &d);
            if (err != 0)
                throw std::runtime_error(std::format("WSAStartup failed: {}", err));
        }
        ~WsaGuard() { WSACleanup(); }
    } guard;
}

inline std::string socket_error_string(int err) {
    char *msg = nullptr;
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(err), 0, reinterpret_cast<LPSTR>(&msg), 0, nullptr);
    std::string s = (n != 0 && msg != nullptr) ? std::string(msg, n) : std::format("error {}", err);
    if (msg != nullptr)
        LocalFree(msg);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    return s;
}

// A blocking recv with SO_RCVTIMEO reports a timeout as WSAETIMEDOUT here and as
// EAGAIN/EWOULDBLOCK on POSIX; either way it means "nothing arrived, try again".
inline bool socket_retry_error(int err) {
    return err == WSAETIMEDOUT || err == WSAEWOULDBLOCK || err == WSAEINTR;
}
#else
using socket_t = int;
inline constexpr socket_t kInvalidSocket = -1;
inline int close_socket(socket_t s) { return ::close(s); }
inline int last_socket_error() { return errno; }
inline void ensure_sockets() {}
inline std::string socket_error_string(int err) { return std::strerror(err); }
inline bool socket_retry_error(int err) {
    return err == EAGAIN || err == EWOULDBLOCK || err == EINTR;
}
#endif

// "host:port", "1.2.3.4:5000" or "[::1]:5000".
struct Endpoint {
    std::string host;
    std::string port;
};

inline Endpoint parse_endpoint(std::string_view s) {
    if (!s.empty() && s.front() == '[') {
        const auto close = s.find(']');
        if (close == std::string_view::npos || close + 1 >= s.size() || s[close + 1] != ':')
            throw std::runtime_error(std::format("malformed address '{}'", s));
        return {std::string(s.substr(1, close - 1)), std::string(s.substr(close + 2))};
    }
    const auto colon = s.rfind(':');
    if (colon == std::string_view::npos)
        throw std::runtime_error(std::format("address '{}' needs a :port", s));
    return {std::string(s.substr(0, colon)), std::string(s.substr(colon + 1))};
}

class Socket {
public:
    Socket() = default;
    explicit Socket(socket_t fd) : m_fd(fd) {}
    ~Socket() {
        if (m_fd != kInvalidSocket)
            close_socket(m_fd);
    }
    Socket(const Socket &) = delete;
    Socket &operator=(const Socket &) = delete;
    Socket(Socket &&other) noexcept : m_fd(other.m_fd) { other.m_fd = kInvalidSocket; }

    socket_t fd() const { return m_fd; }

    // Sets the buffer and reports what the kernel actually granted.  On Linux
    // the request is silently clamped to net.core.rmem_max, which at the rates
    // this stream runs at is the difference between a clean capture and steady
    // loss that looks like a network fault.
    int set_buffer(int option, int bytes) {
        setsockopt(m_fd, SOL_SOCKET, option, reinterpret_cast<const char *>(&bytes), sizeof bytes);
        int granted = 0;
        socklen_t len = sizeof granted;
        if (getsockopt(m_fd, SOL_SOCKET, option, reinterpret_cast<char *>(&granted), &len) != 0)
            return -1;
        // Linux reports double the usable size; halve it so the number printed
        // means what the caller asked for.
#ifdef __linux__
        granted /= 2;
#endif
        return granted;
    }

private:
    socket_t m_fd = kInvalidSocket;
};

// Resolves to a UDP socket.  When `bind_it` is set the address is bound
// (receiver); otherwise it is connected (transmitter), which lets us use
// send() and gets ICMP port-unreachable reported back as an error.
inline Socket udp_socket(const Endpoint &ep, bool bind_it, sockaddr_storage *out_addr = nullptr) {
    ensure_sockets();  // no-op on POSIX; WSAStartup once on Windows

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    if (bind_it)
        hints.ai_flags = AI_PASSIVE;

    addrinfo *res = nullptr;
    const char *node = ep.host.empty() ? nullptr : ep.host.c_str();
    const int err = getaddrinfo(node, ep.port.c_str(), &hints, &res);
    if (err != 0)
        throw std::runtime_error(
            std::format("cannot resolve {}:{}: {}", ep.host, ep.port, gai_strerror(err)));

    for (addrinfo *ai = res; ai != nullptr; ai = ai->ai_next) {
        const socket_t fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd == kInvalidSocket)
            continue;
        int ok;
        if (bind_it) {
            const int one = 1;
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&one),
                       sizeof one);
            ok = ::bind(fd, ai->ai_addr, static_cast<socklen_t>(ai->ai_addrlen)) == 0;
        } else {
            ok = ::connect(fd, ai->ai_addr, static_cast<socklen_t>(ai->ai_addrlen)) == 0;
        }
        if (ok) {
            if (out_addr != nullptr)
                std::memcpy(out_addr, ai->ai_addr, ai->ai_addrlen);
            freeaddrinfo(res);
            return Socket(fd);
        }
        close_socket(fd);
    }
    const std::string what = socket_error_string(last_socket_error());
    freeaddrinfo(res);
    throw std::runtime_error(std::format("cannot {} {}:{}: {}", bind_it ? "bind" : "connect",
                                         ep.host, ep.port, what));
}

}  // namespace ethadc
