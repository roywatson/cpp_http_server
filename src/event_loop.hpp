#pragma once

// Private to the library: the IoModel::Events implementation of http::Server.

#include "connection.hpp" // ResponseWriter
#include "http/listener.hpp"
#include "http/poller.hpp"
#include "http/request.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/server.hpp"
#include "http/socket.hpp"
#include "http/status.hpp"
#include "http/task.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace http::detail {

/// A single-threaded reactor that serves each connection with a coroutine.
/// Server runs one per ServerConfig::loops, each on its own thread; they
/// share nothing but the listener, the connection count and the Router.
///
/// One Poller watches the listener, the loop's wake-up socket and every
/// connection it accepted. A connection stays on the loop that accepted it. Each connection runs a
/// coroutine, serve(), which reads like blocking code (read a request, handle it, send the
/// response, repeat). Where blocking code would wait, the coroutine awaits wait(): it suspends, and
/// the loop resumes it when the socket is ready or its deadline passes.
///
/// So the connection logic is written once, top to bottom, while the loop
/// stays in charge of all waiting: one thread, any number of connections.
class EventLoop {
public:
    /// `listener` may be shared with other loops on other threads; it must
    /// already be non-blocking. `open_connections` counts connections across
    /// all of them, for ServerConfig::max_connections.
    EventLoop(Listener& listener, Socket& wake, const std::atomic<bool>& stopping,
              std::atomic<std::size_t>& open_connections, const ServerConfig& config,
              const Router& router);
    ~EventLoop();

    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;
    EventLoop(EventLoop&&) = delete;
    EventLoop& operator=(EventLoop&&) = delete;

    /// Serves until the server is stopped and every connection has closed.
    void run();

private:
    using Clock = std::chrono::steady_clock;
    struct Connection;

    /// The connection should close without a response.
    struct Close {};

    /// What reading the next request produced: a request, an error status to
    /// answer with before closing, or a reason to close silently.
    using ReadResult = std::variant<Request, Status, Close>;

    /// Suspends a connection's coroutine until its socket is ready for
    /// `interest` or `deadline` passes. `co_await` yields true if the socket
    /// is ready, false on timeout.
    struct Wait {
        EventLoop& loop;
        Connection& connection;
        Interest interest = Interest::Read;
        Clock::time_point deadline;

        // NOLINTNEXTLINE(readability-convert-member-functions-to-static): coroutine protocol
        [[nodiscard]] bool await_ready() const noexcept { return false; }

        void await_suspend(std::coroutine_handle<> waiter);
        [[nodiscard]] bool await_resume() const noexcept;
    };

    /// Suspends a connection's coroutine until the loop's next turn, so the
    /// stack unwinds and other connections get a turn. See serve().
    struct Yield {
        EventLoop& loop;
        Connection& connection;

        // NOLINTNEXTLINE(readability-convert-member-functions-to-static): coroutine protocol
        [[nodiscard]] bool await_ready() const noexcept { return false; }

        void await_suspend(std::coroutine_handle<> waiter);

        void await_resume() const noexcept {}
    };

    // ---- The loop ----
    void dispatch(const PollEvent& event);
    void accept_connections();
    void begin_stop();
    /// Resumes the coroutine waiting on `connection`; closes the connection
    /// if the coroutine has finished.
    void resume(Connection& connection);
    /// Closes `connection` if its coroutine has finished, reporting any
    /// exception it failed with.
    void close_if_finished(Connection& connection);
    void expire_deadlines();
    /// Resumes the connections that yielded during this turn.
    void run_ready();
    [[nodiscard]] std::optional<std::chrono::milliseconds> time_until_next_deadline() const;
    void set_deadline(Connection& connection, Clock::time_point deadline);
    /// Destroys `connection` and its coroutine; the reference dangles afterwards.
    void close(Connection& connection) noexcept;

    // ---- A connection's coroutines ----
    [[nodiscard]] Wait wait(Connection& connection, Interest interest,
                            Clock::time_point deadline) noexcept;
    [[nodiscard]] Yield yield(Connection& connection) noexcept;
    Task<> serve(Connection& connection);
    Task<> reject(Connection& connection);
    Task<ReadResult> read_request(Connection& connection);
    /// Sends everything `writer` produces and logs the response. Returns
    /// false if the connection failed or the body stream threw.
    Task<bool> send(Connection& connection, ResponseWriter writer, std::string method,
                    std::string target);
    /// Sends FIN, then discards input until the client closes (see
    /// Connection::close_gracefully()).
    Task<> linger(Connection& connection);

    Listener& listener_;
    Socket& wake_;
    const std::atomic<bool>& stopping_;
    std::atomic<std::size_t>& open_connections_;
    const ServerConfig& config_;
    const Router& router_;

    Poller poller_;
    std::unordered_map<std::uint64_t, std::unique_ptr<Connection>> connections_;
    /// The deadline of each waiting connection, soonest first.
    std::set<std::pair<Clock::time_point, std::uint64_t>> deadlines_;
    /// Connections that yielded, to resume on the next turn.
    std::vector<std::uint64_t> ready_;
    std::uint64_t next_token_;
    bool accepting_{true};
    std::vector<PollEvent> events_;
    std::array<std::byte, 16384> read_buffer_{}; ///< Shared: one coroutine runs at a time.
};

} // namespace http::detail
