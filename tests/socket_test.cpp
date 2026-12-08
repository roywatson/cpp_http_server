#include "http/socket.hpp"
#include "support/net.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using http::Socket;
using http::test::as_bytes;
using http::test::make_socket_pair;
using http::test::read_exactly;
using http::test::write_string;

namespace {

[[nodiscard]] bool is_fd_open(int fd) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): fcntl is variadic by definition
    return ::fcntl(fd, F_GETFD) != -1 || errno != EBADF;
}

} // namespace

TEST_CASE("A default-constructed Socket owns nothing", "[socket]") {
    const Socket socket;

    CHECK_FALSE(socket.is_open());
    CHECK(socket.native_handle() == -1);
}

TEST_CASE("Socket closes its descriptor when destroyed", "[socket]") {
    auto [a, b] = make_socket_pair();
    const int fd = a.native_handle();
    REQUIRE(is_fd_open(fd));

    {
        const Socket doomed = std::move(a);
    }

    CHECK_FALSE(is_fd_open(fd));
}

TEST_CASE("Socket moves transfer ownership", "[socket]") {
    auto [a, b] = make_socket_pair();
    const int fd_a = a.native_handle();

    SECTION("move construction leaves the source empty") {
        const Socket moved{std::move(a)};

        CHECK(moved.native_handle() == fd_a);
        CHECK_FALSE(a.is_open()); // NOLINT(bugprone-use-after-move): checking moved-from state
    }

    SECTION("move assignment closes the target's old descriptor") {
        const int fd_b = b.native_handle();

        b = std::move(a);

        CHECK(b.native_handle() == fd_a);
        CHECK_FALSE(a.is_open()); // NOLINT(bugprone-use-after-move): checking moved-from state
        CHECK_FALSE(is_fd_open(fd_b));
    }
}

TEST_CASE("Socket::release gives up ownership without closing", "[socket]") {
    auto [a, b] = make_socket_pair();
    const int fd = a.release();

    CHECK_FALSE(a.is_open());
    CHECK(is_fd_open(fd));

    Socket{fd}.close();
    CHECK_FALSE(is_fd_open(fd));
}

TEST_CASE("Socket transfers data in both directions", "[socket]") {
    auto [a, b] = make_socket_pair();

    write_string(a, "ping");
    CHECK(read_exactly(b, 4) == "ping");

    write_string(b, "pong");
    CHECK(read_exactly(a, 4) == "pong");
}

TEST_CASE("Socket::read_some reports end of stream as zero bytes", "[socket]") {
    auto [a, b] = make_socket_pair();
    a.close();

    std::array<std::byte, 16> buffer{};
    std::error_code ec;
    const std::size_t n = b.read_some(buffer, ec);

    CHECK(n == 0);
    CHECK_FALSE(ec);
}

TEST_CASE("Socket::write_all reports a closed peer without raising SIGPIPE", "[socket]") {
    auto [a, b] = make_socket_pair();
    b.close();

    // If SIGPIPE were raised, the default action would kill the test process.
    std::error_code ec;
    a.write_all(as_bytes("hello"), ec);

    CHECK(ec == std::errc::broken_pipe);
}

TEST_CASE("Socket::write_all sends everything despite partial writes", "[socket]") {
    auto [writer, reader] = make_socket_pair();

    // A small send buffer forces the kernel to accept the payload in pieces.
    const int small_buffer = 4096;
    REQUIRE(::setsockopt(writer.native_handle(), SOL_SOCKET, SO_SNDBUF, &small_buffer,
                         sizeof(small_buffer)) == 0);

    constexpr std::size_t payload_size = std::size_t{1024} * 1024;
    std::vector<std::byte> payload(payload_size);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::byte>(i % 251);
    }

    std::string received;
    std::jthread consumer{[&reader, &received] { received = read_exactly(reader, payload_size); }};

    std::error_code ec;
    const std::size_t written = writer.write_all(payload, ec);
    consumer.join();

    REQUIRE_FALSE(ec);
    CHECK(written == payload_size);
    REQUIRE(received.size() == payload_size);
    for (std::size_t i = 0; i < payload_size; ++i) {
        if (static_cast<std::uint8_t>(received[i]) != i % 251) {
            FAIL("payload corrupted at byte " << i);
        }
    }
}

TEST_CASE("Socket::read_some times out when a receive timeout is set", "[socket]") {
    using namespace std::chrono_literals;

    auto [a, b] = make_socket_pair();
    b.set_receive_timeout(50ms);

    std::array<std::byte, 16> buffer{};
    std::error_code ec;
    const auto start = std::chrono::steady_clock::now();
    const std::size_t n = b.read_some(buffer, ec);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    CHECK(n == 0);
    CHECK(ec == std::errc::timed_out);
    CHECK(elapsed >= 40ms);
}

TEST_CASE("A non-blocking socket reports would-block instead of waiting", "[socket]") {
    std::array<int, 2> fds{};
    REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds.data()) == 0);
    Socket a{fds[0]};
    const Socket b{fds[1]};
    a.set_non_blocking(true);
    CHECK(a.is_non_blocking());

    std::array<std::byte, 16> buffer{};
    std::error_code ec;
    CHECK(a.read_some(buffer, ec) == 0);
    CHECK(ec == std::errc::operation_would_block);

    // Fill the send buffer: write_some eventually accepts nothing more.
    const std::vector<std::byte> chunk(65536);
    std::size_t total = 0;
    for (int i = 0; i < 1000; ++i) {
        total += a.write_some(chunk, ec);
        if (ec) {
            break;
        }
    }
    CHECK(ec == std::errc::operation_would_block);
    CHECK(total > 0);

    const Socket moved = std::move(a);
    CHECK(moved.is_non_blocking());
}
