#pragma once

#include <chrono>
#include <cstddef>
#include <span>
#include <system_error>

namespace http {

/// Which direction(s) of a connection Socket::shutdown() closes.
enum class ShutdownMode { Read, Write, Both };

/// Owns a POSIX socket file descriptor and closes it on destruction.
///
/// Socket is move-only: exactly one object owns a given descriptor.
///
/// Error handling follows the std::filesystem convention:
/// - Operations whose failure is part of normal network life (a read, a
///   write) report it through a `std::error_code&` parameter and never throw.
/// - Configuration calls that should not fail on a healthy socket throw
///   `std::system_error`.
class Socket {
public:
    /// Creates an empty socket that owns nothing.
    Socket() noexcept = default;

    /// Takes ownership of `fd`. Pass -1 for an empty socket.
    explicit Socket(int fd) noexcept;

    ~Socket();

    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;

    [[nodiscard]] bool is_open() const noexcept { return fd_ != invalid_fd; }

    [[nodiscard]] int native_handle() const noexcept { return fd_; }

    /// Gives up ownership and returns the descriptor without closing it.
    [[nodiscard]] int release() noexcept;

    /// Closes the descriptor now, if one is owned. Safe to call more than once.
    void close() noexcept;

    /// Reads up to `buffer.size()` bytes. Returns the number of bytes read.
    /// A return of 0 with no error means the peer closed the connection.
    /// `buffer` must not be empty.
    ///
    /// A blocking socket waits until at least one byte is available; if a
    /// receive timeout is set and expires, `ec` is set to
    /// `std::errc::timed_out`. A non-blocking socket with nothing to read
    /// sets `ec` to `std::errc::operation_would_block` instead.
    [[nodiscard]] std::size_t read_some(std::span<std::byte> buffer, std::error_code& ec) noexcept;

    /// Writes all of `data`, retrying after partial writes and interrupted
    /// system calls. Returns the number of bytes written, which is less than
    /// `data.size()` only if `ec` is set.
    ///
    /// Writing to a connection the peer has closed sets `ec` to
    /// `std::errc::broken_pipe` and never raises SIGPIPE.
    std::size_t write_all(std::span<const std::byte> data, std::error_code& ec) noexcept;

    /// Writes as much of `data` as the socket accepts in one call and
    /// returns the number of bytes written, for non-blocking sockets. When
    /// the send buffer is full, `ec` is `std::errc::operation_would_block`.
    /// Never raises SIGPIPE.
    std::size_t write_some(std::span<const std::byte> data, std::error_code& ec) noexcept;

    /// Switches the descriptor between blocking and non-blocking mode (for an
    /// event loop). Throws std::system_error on failure.
    void set_non_blocking(bool enabled);

    [[nodiscard]] bool is_non_blocking() const noexcept { return non_blocking_; }

    /// Limits how long `read_some` blocks. A zero duration means no limit.
    /// Throws std::system_error on failure.
    void set_receive_timeout(std::chrono::milliseconds timeout);

    /// As above, but reports failure through `ec`. On a live connection this
    /// is part of normal I/O: macOS, for example, fails with EINVAL once the
    /// peer has reset the connection.
    void set_receive_timeout(std::chrono::milliseconds timeout, std::error_code& ec) noexcept;

    /// Limits how long `write_all` blocks waiting for the peer to accept
    /// more data. On expiry `write_all` sets `std::errc::timed_out`. A zero
    /// duration means no limit. Throws std::system_error on failure.
    void set_send_timeout(std::chrono::milliseconds timeout);

    /// As above, but reports failure through `ec`.
    void set_send_timeout(std::chrono::milliseconds timeout, std::error_code& ec) noexcept;

    /// Shuts down one or both directions without closing the descriptor.
    ///
    /// After shutting down Read, a `read_some` blocked in another thread
    /// returns 0 (end of stream), which makes this the way to wake a worker
    /// waiting on an idle connection. Shutting down Write sends FIN to the
    /// peer. Errors are ignored: they only mean the connection is already gone.
    void shutdown(ShutdownMode mode) noexcept;

    /// Makes closing the socket reset the connection (RST) instead of
    /// ending it normally (FIN), so the peer can tell that what it received
    /// is incomplete. Errors are ignored, as for shutdown().
    void reset_on_close() noexcept;

private:
    /// The error for EAGAIN, which means different things in the two modes.
    [[nodiscard]] std::error_code would_block_error() const noexcept;

    static constexpr int invalid_fd = -1;

    int fd_{invalid_fd};
    bool non_blocking_{false};
};

} // namespace http
