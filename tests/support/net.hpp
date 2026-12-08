#pragma once

// Networking helpers for tests: connected socket pairs, loopback clients, and
// conversions between strings and byte spans.

#include "http/socket.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace http::test {

/// A connected pair of local stream sockets (socketpair(2)).
[[nodiscard]] std::pair<Socket, Socket> make_socket_pair();

/// Opens a TCP connection to 127.0.0.1:`port`. Throws std::system_error on failure.
[[nodiscard]] Socket connect_loopback(std::uint16_t port);

/// Reads from `socket` until `count` bytes arrive or the peer closes.
/// Throws std::system_error on a read error.
[[nodiscard]] std::string read_exactly(Socket& socket, std::size_t count);

/// Writes all of `text`. Throws std::system_error on failure.
void write_string(Socket& socket, std::string_view text);

[[nodiscard]] inline std::span<const std::byte> as_bytes(std::string_view text) noexcept {
    return std::as_bytes(std::span{text});
}

} // namespace http::test
