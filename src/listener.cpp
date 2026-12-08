#include "http/listener.hpp"

#include "last_error.hpp"

#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <memory>
#include <netdb.h>
#include <stdexcept>
#include <string>

namespace http {

using detail::last_error;

namespace {

struct AddrInfoDeleter {
    void operator()(addrinfo* info) const noexcept { ::freeaddrinfo(info); }
};

using AddrInfoPtr = std::unique_ptr<addrinfo, AddrInfoDeleter>;

/// Resolves `host`:`port` to the list of addresses a server can bind to.
[[nodiscard]] AddrInfoPtr resolve_passive(std::string_view host, std::uint16_t port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    const std::string host_str{host};
    const std::string port_str = std::to_string(port);

    addrinfo* result = nullptr;
    if (const int rc = ::getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &result);
        rc != 0) {
        throw std::runtime_error("cannot resolve '" + host_str + "': " + ::gai_strerror(rc));
    }
    return AddrInfoPtr{result};
}

/// Reads back the port the socket was actually bound to (relevant for port 0).
[[nodiscard]] std::uint16_t bound_port(const Socket& socket) {
    sockaddr_storage addr{};
    socklen_t len = sizeof(addr);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): BSD sockets API
    if (::getsockname(socket.native_handle(), reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        throw std::system_error(last_error(), "getsockname");
    }

    // The sockaddr_* types alias sockaddr_storage by design of the sockets API.
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
    switch (addr.ss_family) {
    case AF_INET:
        return ntohs(reinterpret_cast<const sockaddr_in*>(&addr)->sin_port);
    case AF_INET6:
        return ntohs(reinterpret_cast<const sockaddr_in6*>(&addr)->sin6_port);
    default:
        throw std::runtime_error("getsockname returned an unexpected address family");
    }
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
}

/// Creates a socket for `addr`, then binds and listens on it.
[[nodiscard]] Socket bind_and_listen(const addrinfo& addr, int backlog, std::error_code& ec) {
    Socket socket{::socket(addr.ai_family, addr.ai_socktype, addr.ai_protocol)};
    if (!socket.is_open()) {
        ec = last_error();
        return {};
    }

    // Lets a restarted server rebind while old connections sit in TIME_WAIT.
    const int enable = 1;
    if (::setsockopt(socket.native_handle(), SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable)) !=
            0 ||
        ::bind(socket.native_handle(), addr.ai_addr, addr.ai_addrlen) != 0 ||
        ::listen(socket.native_handle(), backlog) != 0) {
        ec = last_error();
        return {};
    }
    return socket;
}

} // namespace

Listener::Listener(std::string_view host, std::uint16_t port, int backlog) {
    const AddrInfoPtr addresses = resolve_passive(host, port);

    // Try each resolved address in turn and keep the first that works.
    std::error_code ec;
    for (const addrinfo* addr = addresses.get(); addr != nullptr; addr = addr->ai_next) {
        socket_ = bind_and_listen(*addr, backlog, ec);
        if (socket_.is_open()) {
            port_ = bound_port(socket_);
            return;
        }
    }
    throw std::system_error(ec,
                            "cannot listen on " + std::string{host} + ":" + std::to_string(port));
}

Socket Listener::accept(std::error_code& ec) noexcept {
    ec.clear();
    for (;;) {
        const int fd = ::accept(socket_.native_handle(), nullptr, nullptr);
        if (fd >= 0) {
            return Socket{fd};
        }
        if (errno == EINTR) {
            continue;
        }
        ec = last_error();
        return {};
    }
}

} // namespace http
