#include "support/net.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <system_error>

namespace http::test {

namespace {

[[nodiscard]] std::error_code last_error() noexcept {
    return {errno, std::system_category()};
}

} // namespace

std::pair<Socket, Socket> make_socket_pair() {
    std::array<int, 2> fds{};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds.data()) != 0) {
        throw std::system_error(last_error(), "socketpair");
    }
    return {Socket{fds[0]}, Socket{fds[1]}};
}

Socket connect_loopback(std::uint16_t port) {
    Socket socket{::socket(AF_INET, SOCK_STREAM, 0)};
    if (!socket.is_open()) {
        throw std::system_error(last_error(), "socket");
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): BSD sockets API
    if (::connect(socket.native_handle(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) !=
        0) {
        throw std::system_error(last_error(), "connect");
    }
    return socket;
}

std::string read_exactly(Socket& socket, std::size_t count) {
    std::string result;
    std::array<std::byte, 4096> buffer{};
    while (result.size() < count) {
        std::error_code ec;
        const std::size_t n = socket.read_some(buffer, ec);
        if (ec) {
            throw std::system_error(ec, "read_some");
        }
        if (n == 0) {
            break;
        }
        const auto received = std::span{buffer}.first(n);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes to chars
        result.append(reinterpret_cast<const char*>(received.data()), received.size());
    }
    return result;
}

void write_string(Socket& socket, std::string_view text) {
    std::error_code ec;
    socket.write_all(as_bytes(text), ec);
    if (ec) {
        throw std::system_error(ec, "write_all");
    }
}

} // namespace http::test
