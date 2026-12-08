#pragma once

#include "http/socket.hpp"

#include <cstdint>
#include <string_view>
#include <system_error>

namespace http {

/// A TCP socket that is bound to a local address and listening for connections.
class Listener {
public:
    /// How many connections may wait to be accepted. Generous, because a
    /// full queue makes the kernel reset new connections during a burst.
    /// The kernel caps it: kern.ipc.somaxconn (128 by default) on macOS,
    /// net.core.somaxconn (4096 on recent kernels) on Linux.
    static constexpr int default_backlog = 4096;

    /// Binds to `host`:`port` and starts listening. `host` can be a numeric
    /// IPv4/IPv6 address or a host name. Port 0 asks the OS for a free
    /// ephemeral port; port() returns the one it chose.
    ///
    /// Throws std::system_error if the address can't be resolved or bound.
    Listener(std::string_view host, std::uint16_t port, int backlog = default_backlog);

    /// Blocks until a client connects and returns the connected socket.
    ///
    /// On failure `ec` is set and the returned Socket is empty. Errors such
    /// as a client aborting the connection mid-handshake are expected, and
    /// the caller should keep accepting.
    [[nodiscard]] Socket accept(std::error_code& ec) noexcept;

    /// Makes accept() return at once with `std::errc::operation_would_block`
    /// when no client is waiting, for an event loop. Throws
    /// std::system_error on failure.
    void set_non_blocking(bool enabled) { socket_.set_non_blocking(enabled); }

    /// The listening descriptor, e.g. for poll(). The Listener keeps ownership.
    [[nodiscard]] int native_handle() const noexcept { return socket_.native_handle(); }

    /// The local port the listener is bound to. Still valid after close().
    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

    /// Stops listening: new connections are refused, and those waiting in
    /// the backlog, never accepted, are reset.
    void close() noexcept { socket_.close(); }

private:
    Socket socket_;
    std::uint16_t port_{0};
};

} // namespace http
