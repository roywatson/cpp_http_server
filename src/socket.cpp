#include "http/socket.hpp"

#include "last_error.hpp"
#include "narrow.hpp"

#include <sys/socket.h>
#include <sys/time.h>

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <utility>

namespace http {

using detail::last_error;

namespace {

/// Whether an errno value means "try again later". EAGAIN and EWOULDBLOCK
/// are the same value on Linux and macOS, but POSIX allows them to differ;
/// comparing with both would be flagged as redundant (GCC -Wlogical-op).
[[nodiscard]] bool is_would_block(int error) noexcept {
#if EAGAIN == EWOULDBLOCK
    return error == EAGAIN;
#else
    return error == EAGAIN || error == EWOULDBLOCK;
#endif
}

} // namespace

Socket::Socket(int fd) noexcept
    : fd_{fd} {}

Socket::~Socket() {
    close();
}

Socket::Socket(Socket&& other) noexcept
    : fd_{other.fd_}
    , non_blocking_{other.non_blocking_} {
    static_cast<void>(other.release());
}

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        close();
        non_blocking_ = other.non_blocking_;
        fd_ = other.release();
    }
    return *this;
}

int Socket::release() noexcept {
    non_blocking_ = false;
    return std::exchange(fd_, invalid_fd);
}

void Socket::close() noexcept {
    if (is_open()) {
        // close() is not retried on EINTR: on Linux the descriptor is already
        // released by then, and retrying could close an unrelated, reused fd.
        static_cast<void>(::close(release()));
    }
}

std::size_t Socket::read_some(std::span<std::byte> buffer, std::error_code& ec) noexcept {
    ec.clear();
    for (;;) {
        const ssize_t n = ::recv(fd_, buffer.data(), buffer.size(), 0);
        if (n >= 0) {
            return static_cast<std::size_t>(n);
        }
        if (errno == EINTR) {
            continue;
        }
        ec = is_would_block(errno) ? would_block_error() : last_error();
        return 0;
    }
}

std::size_t Socket::write_all(std::span<const std::byte> data, std::error_code& ec) noexcept {
    ec.clear();
    std::size_t written = 0;
    while (written < data.size()) {
        const auto remaining = data.subspan(written);
        // MSG_NOSIGNAL turns SIGPIPE into an EPIPE error on both Linux and macOS.
        const ssize_t n = ::send(fd_, remaining.data(), remaining.size(), MSG_NOSIGNAL);
        if (n >= 0) {
            written += static_cast<std::size_t>(n);
            continue;
        }
        if (errno == EINTR) {
            continue;
        }
        ec = is_would_block(errno) ? would_block_error() : last_error();
        break;
    }
    return written;
}

std::size_t Socket::write_some(std::span<const std::byte> data, std::error_code& ec) noexcept {
    ec.clear();
    for (;;) {
        const ssize_t n = ::send(fd_, data.data(), data.size(), MSG_NOSIGNAL);
        if (n >= 0) {
            return static_cast<std::size_t>(n);
        }
        if (errno == EINTR) {
            continue;
        }
        ec = is_would_block(errno) ? would_block_error() : last_error();
        return 0;
    }
}

void Socket::set_non_blocking(bool enabled) {
    const int flags = ::fcntl(fd_, F_GETFL); // NOLINT(cppcoreguidelines-pro-type-vararg)
    if (flags < 0) {
        throw std::system_error(last_error(), "fcntl(F_GETFL)");
    }
    const auto mask = static_cast<unsigned>(O_NONBLOCK);
    const auto current = static_cast<unsigned>(flags);
    const auto updated = enabled ? (current | mask) : (current & ~mask);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): fcntl is the only way
    if (::fcntl(fd_, F_SETFL, static_cast<int>(updated)) != 0) {
        throw std::system_error(last_error(), "fcntl(F_SETFL)");
    }
    non_blocking_ = enabled;
}

std::error_code Socket::would_block_error() const noexcept {
    // A blocking socket only reports EAGAIN when SO_RCVTIMEO or SO_SNDTIMEO
    // expires; a non-blocking one, whenever it would have to wait.
    return std::make_error_code(non_blocking_ ? std::errc::operation_would_block
                                              : std::errc::timed_out);
}

namespace {

void set_timeout_option(int fd, int option, std::chrono::milliseconds timeout,
                        std::error_code& ec) noexcept {
    using std::chrono::duration_cast;
    using std::chrono::microseconds;
    using std::chrono::seconds;

    const auto secs = duration_cast<seconds>(timeout);
    const auto usecs = duration_cast<microseconds>(timeout - secs);

    timeval tv{};
    tv.tv_sec = detail::narrow<decltype(tv.tv_sec)>(secs.count());
    tv.tv_usec = detail::narrow<decltype(tv.tv_usec)>(usecs.count());

    ec.clear();
    if (::setsockopt(fd, SOL_SOCKET, option, &tv, sizeof(tv)) != 0) {
        ec = last_error();
    }
}

} // namespace

void Socket::set_receive_timeout(std::chrono::milliseconds timeout) {
    std::error_code ec;
    set_receive_timeout(timeout, ec);
    if (ec) {
        throw std::system_error(ec, "setsockopt(SO_RCVTIMEO)");
    }
}

void Socket::set_receive_timeout(std::chrono::milliseconds timeout, std::error_code& ec) noexcept {
    set_timeout_option(fd_, SO_RCVTIMEO, timeout, ec);
}

void Socket::set_send_timeout(std::chrono::milliseconds timeout) {
    std::error_code ec;
    set_send_timeout(timeout, ec);
    if (ec) {
        throw std::system_error(ec, "setsockopt(SO_SNDTIMEO)");
    }
}

void Socket::set_send_timeout(std::chrono::milliseconds timeout, std::error_code& ec) noexcept {
    set_timeout_option(fd_, SO_SNDTIMEO, timeout, ec);
}

void Socket::reset_on_close() noexcept {
    // A zero linger time makes close() discard unsent data and send RST.
    const ::linger option{.l_onoff = 1, .l_linger = 0};
    static_cast<void>(::setsockopt(fd_, SOL_SOCKET, SO_LINGER, &option, sizeof(option)));
}

void Socket::shutdown(ShutdownMode mode) noexcept {
    int how = SHUT_RDWR;
    switch (mode) {
    case ShutdownMode::Read:
        how = SHUT_RD;
        break;
    case ShutdownMode::Write:
        how = SHUT_WR;
        break;
    case ShutdownMode::Both:
        how = SHUT_RDWR;
        break;
    }
    static_cast<void>(::shutdown(fd_, how));
}

} // namespace http
