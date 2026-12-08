#include "event_loop.hpp"

#include "connection.hpp"
#include "http/request_parser.hpp"

#include <algorithm>
#include <exception>
#include <format>
#include <span>
#include <system_error>

namespace http::detail {

namespace {

using namespace std::chrono_literals;

constexpr std::uint64_t listener_token = 0;
constexpr std::uint64_t wake_token = 1;
constexpr std::uint64_t first_connection_token = 2;

/// Events handled per wait, and connections accepted per readiness event,
/// so that a flood of new connections can't starve existing ones.
constexpr std::size_t max_events = 256;
constexpr int max_accepts_per_event = 64;

/// When the server stops, an idle connection gets this long for a request
/// that may already be on its way (e.g. a client that just connected).
constexpr std::chrono::milliseconds idle_grace_on_stop = 50ms;

/// Connections beyond max_connections that may be answering 503 at once.
constexpr std::size_t max_rejecting = 1024;

[[nodiscard]] bool would_block(const std::error_code& ec) noexcept {
    return ec == std::errc::operation_would_block ||
           ec == std::errc::resource_unavailable_try_again;
}

} // namespace

struct EventLoop::Connection {
    Connection(std::uint64_t connection_token, Socket connection_socket, const ServerConfig& config)
        : token{connection_token}
        , transport{std::move(connection_socket), config.tls.get()}
        , parser{config.parser_limits} {}

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&&) = delete;
    Connection& operator=(Connection&&) = delete;
    ~Connection() = default;

    std::uint64_t token;
    Transport transport;
    RequestParser parser;
    std::string input;
    Clock::time_point request_started_at;

    // Set while the coroutine is suspended in wait().
    std::coroutine_handle<> waiter;
    Interest interest = Interest::Read;
    Clock::time_point deadline;
    bool timed_out = false;
    /// Waiting for the first byte of a request; closed early on stop.
    bool idle = false;
    /// Suspended in yield(): only run_ready() may resume it.
    bool yielded = false;
    /// How many times the loop has resumed the coroutine; lets serve() tell
    /// whether a request was handled without ever suspending.
    std::uint64_t resumes = 0;

    // Declared last, so it is destroyed first: the coroutine frame refers to
    // the members above.
    Task<> task;
};

// ---- Waiting ------------------------------------------------------------------

EventLoop::Wait EventLoop::wait(Connection& connection, Interest interest,
                                Clock::time_point deadline) noexcept {
    return Wait{
        .loop = *this, .connection = connection, .interest = interest, .deadline = deadline};
}

void EventLoop::Wait::await_suspend(std::coroutine_handle<> waiter) {
    // If this throws (the poller failed), the coroutine resumes with the
    // exception, as if the wait itself had thrown.
    if (connection.interest != interest) {
        loop.poller_.modify(connection.transport.socket().native_handle(), interest,
                            connection.token);
        connection.interest = interest;
    }
    loop.set_deadline(connection, deadline);
    connection.timed_out = false;
    connection.waiter = waiter;
}

bool EventLoop::Wait::await_resume() const noexcept {
    return !connection.timed_out;
}

EventLoop::Yield EventLoop::yield(Connection& connection) noexcept {
    return Yield{.loop = *this, .connection = connection};
}

void EventLoop::Yield::await_suspend(std::coroutine_handle<> waiter) {
    // No deadline while yielded: the connection runs again on the next turn.
    loop.deadlines_.erase({connection.deadline, connection.token});
    connection.yielded = true;
    connection.waiter = waiter;
    loop.ready_.push_back(connection.token);
}

// ---- The loop -----------------------------------------------------------------

EventLoop::EventLoop(Listener& listener, Socket& wake, const std::atomic<bool>& stopping,
                     std::atomic<std::size_t>& open_connections, const ServerConfig& config,
                     const Router& router)
    : listener_{listener}
    , wake_{wake}
    , stopping_{stopping}
    , open_connections_{open_connections}
    , config_{config}
    , router_{router}
    , next_token_{first_connection_token}
    , events_(max_events) {}

EventLoop::~EventLoop() = default;

void EventLoop::run() {
    wake_.set_non_blocking(true);
    poller_.add_shared(listener_.native_handle(), listener_token);
    poller_.add(wake_.native_handle(), Interest::Read, wake_token);

    while (accepting_ || !connections_.empty()) {
        // Connections that yielded are ready now, so don't sleep.
        const auto timeout = ready_.empty() ? time_until_next_deadline() : 0ms;
        const std::size_t count = poller_.wait(events_, timeout);
        for (const PollEvent& event : std::span{events_}.first(count)) {
            dispatch(event);
        }
        expire_deadlines();
        run_ready();
    }
}

void EventLoop::dispatch(const PollEvent& event) {
    if (event.token == listener_token) {
        accept_connections();
        return;
    }
    if (event.token == wake_token) {
        begin_stop();
        return;
    }
    // Not finding the connection is normal: an earlier event in the same
    // batch may have closed it.
    const auto it = connections_.find(event.token);
    if (it == connections_.end()) {
        return;
    }
    Connection& connection = *it->second;
    const bool wanted = event.hangup ||
                        (event.readable && has(connection.interest, Interest::Read)) ||
                        (event.writable && has(connection.interest, Interest::Write));
    if (connection.waiter && !connection.yielded && wanted) {
        resume(connection);
    }
}

void EventLoop::resume(Connection& connection) {
    ++connection.resumes;
    std::exchange(connection.waiter, {}).resume();
    close_if_finished(connection);
}

void EventLoop::close_if_finished(Connection& connection) {
    if (!connection.task.done()) {
        return; // Waiting again.
    }
    try {
        connection.task.result(); // Rethrows what the coroutine failed with.
    } catch (const std::exception& e) {
        report_error(config_, "connection error", e.what());
    }
    close(connection);
}

void EventLoop::accept_connections() {
    for (int i = 0; i < max_accepts_per_event && accepting_; ++i) {
        std::error_code ec;
        Socket socket = listener_.accept(ec);
        if (ec) {
            if (would_block(ec)) {
                return; // No more clients waiting.
            }
            if (ec != std::errc::connection_aborted) {
                report_error(config_, "accept failed", ec.message());
                return;
            }
            continue;
        }

        // Beyond max_connections a connection is still taken on, briefly, to
        // answer 503 and linger. Beyond that slack too, it is closed at once:
        // under a flood a reset is acceptable, unbounded memory is not.
        //
        // The count is shared by every loop. Loads and increments race, so
        // the limit can be overshot by at most one connection per loop.
        const std::size_t open = open_connections_.load();
        const bool over_limit = open >= config_.max_connections;
        if (over_limit && open >= config_.max_connections + max_rejecting) {
            log_access(config_, "-", "-", Status::ServiceUnavailable, 0, {});
            continue;
        }

        socket.set_non_blocking(true);
        const std::uint64_t token = next_token_++;
        std::unique_ptr<Connection> owned;
        try {
            owned = std::make_unique<Connection>(token, std::move(socket), config_);
        } catch (const std::exception& e) { // Creating the TLS session failed.
            report_error(config_, "connection error", e.what());
            continue;
        }
        poller_.add(owned->transport.socket().native_handle(), Interest::Read, token);
        Connection& connection = *connections_.emplace(token, std::move(owned)).first->second;
        open_connections_.fetch_add(1);

        // Run the coroutine up to its first wait (or to its end).
        connection.task = over_limit ? reject(connection) : serve(connection);
        connection.task.start();
        close_if_finished(connection);
    }
}

void EventLoop::begin_stop() {
    // Drain the wake-up bytes. With level-triggered events, leaving one
    // would wake the loop again at once.
    std::error_code ec;
    while (wake_.read_some(read_buffer_, ec) > 0 && !ec) {
    }
    if (!accepting_) {
        return;
    }
    accepting_ = false;
    poller_.remove(listener_.native_handle());

    // Requests in progress are finished; responses from now on say
    // "Connection: close". Idle connections get a short grace period in case
    // a request is already on its way; then their wait times out and they
    // close.
    const auto grace = Clock::now() + idle_grace_on_stop;
    for (const auto& [token, connection] : connections_) {
        if (connection->idle && connection->waiter && connection->deadline > grace) {
            set_deadline(*connection, grace);
        }
    }
}

void EventLoop::expire_deadlines() {
    const auto now = Clock::now();
    while (!deadlines_.empty() && deadlines_.begin()->first <= now) {
        const std::uint64_t token = deadlines_.begin()->second;
        deadlines_.erase(deadlines_.begin());
        Connection& connection = *connections_.at(token);
        if (connection.waiter && !connection.yielded) {
            connection.timed_out = true;
            resume(connection);
        }
    }
}

void EventLoop::run_ready() {
    // Swapped out first: a resumed coroutine may yield again, for the next turn.
    std::vector<std::uint64_t> ready;
    ready.swap(ready_);
    for (const std::uint64_t token : ready) {
        const auto it = connections_.find(token);
        if (it != connections_.end() && it->second->yielded) {
            it->second->yielded = false;
            resume(*it->second);
        }
    }
}

std::optional<std::chrono::milliseconds> EventLoop::time_until_next_deadline() const {
    if (deadlines_.empty()) {
        return std::nullopt; // Nothing to time out: sleep until an event.
    }
    const auto remaining = deadlines_.begin()->first - Clock::now();
    // Rounded up, so the loop doesn't wake just before a deadline and spin.
    return std::max(std::chrono::ceil<std::chrono::milliseconds>(remaining), 0ms);
}

void EventLoop::set_deadline(Connection& connection, Clock::time_point deadline) {
    deadlines_.erase({connection.deadline, connection.token});
    connection.deadline = deadline;
    deadlines_.emplace(deadline, connection.token);
}

void EventLoop::close(Connection& connection) noexcept {
    const std::uint64_t token = connection.token;
    deadlines_.erase({connection.deadline, token});
    poller_.remove(connection.transport.socket().native_handle());
    connections_.erase(token); // Destroys the coroutine, then closes the socket.
    open_connections_.fetch_sub(1);
}

// ---- A connection ---------------------------------------------------------------
//
// These coroutines mirror detail::Connection, the thread pool's blocking
// implementation: the same steps in the same order, with `co_await wait(...)`
// where that code blocks in read() or write() with a socket timeout.
//
// They take the Connection by reference, which the C++ Core Guidelines
// (CP.53) warn against: a coroutine can outlive what a reference refers to.
// Here it can't. Each Connection owns its coroutine (Connection::task,
// declared last so it is destroyed first), and the loop only destroys a
// Connection by erasing it, which destroys the coroutine first.
// NOLINTBEGIN(cppcoreguidelines-avoid-reference-coroutine-parameters)

Task<> EventLoop::serve(Connection& connection) {
    for (std::size_t served = 1;; ++served) {
        const std::uint64_t resumes_at_start = connection.resumes;
        ReadResult result = co_await read_request(connection);

        if (std::holds_alternative<Close>(result)) {
            co_return;
        }
        if (const Status* status = std::get_if<Status>(&result)) {
            if (co_await send(connection,
                              ResponseWriter{Response::error(*status), false, false,
                                             Version::Http11, config_},
                              "-", "-")) {
                co_await linger(connection);
            }
            co_return;
        }

        const Request& request = std::get<Request>(result);
        // Handlers run on the loop thread: a slow one delays every connection.
        Response response = router_.handle(request);
        // Decided after the handler ran, so a stop requested meanwhile is seen.
        ResponseWriter writer{std::move(response),
                              request.keep_alive() &&
                                  served < config_.max_requests_per_connection && !stopping_.load(),
                              request.method == Method::Head, request.version, config_};
        const bool keep_alive = writer.keep_alive();

        const bool sent = co_await send(connection, std::move(writer),
                                        std::string{to_string(request.method)}, request.target);
        if (!sent) {
            co_return;
        }
        if (!keep_alive) {
            co_await linger(connection);
            co_return;
        }

        // A request handled without ever suspending (e.g. one of many a
        // client pipelined) yields before the next one. That gives other
        // connections a turn, and it unwinds the stack: each child task
        // that finishes without suspending resumes its parent through
        // symmetric transfer, which only avoids stack growth when the
        // compiler emits a tail call. Clang always does; GCC not below -O2.
        if (connection.resumes == resumes_at_start) {
            co_await yield(connection);
        }
    }
}

// Answers 503 to a connection there is no room for. With TLS, closes it:
// the client couldn't read a 503 sent before the handshake, and doing the
// handshake is the work there's no room for.
Task<> EventLoop::reject(Connection& connection) {
    connection.request_started_at = Clock::now();
    if (connection.transport.is_tls()) {
        log_access(config_, "-", "-", Status::ServiceUnavailable, 0, {});
        co_return;
    }
    Response response = Response::error(Status::ServiceUnavailable);
    response.headers.set("Retry-After", "1");
    if (co_await send(connection,
                      ResponseWriter{std::move(response), false, false, Version::Http11, config_},
                      "-", "-")) {
        co_await linger(connection);
    }
}

Task<EventLoop::ReadResult> EventLoop::read_request(Connection& connection) {
    // Bytes left over from a pipelined request mean the next one has started.
    bool started = false;
    Clock::time_point deadline;
    const auto start_request = [&] {
        started = true;
        connection.request_started_at = Clock::now();
        deadline = connection.request_started_at + config_.timeouts.request;
    };
    // Idle, a connection may wait up to the idle timeout; once a request has
    // started, all of it must arrive by its deadline, or the client gets 408.
    if (connection.input.empty()) {
        deadline = Clock::now() + config_.timeouts.idle;
    } else {
        start_request();
    }

    for (;;) {
        const ParseResult parsed = connection.parser.parse(connection.input);
        connection.input.erase(0, parsed.consumed);
        if (parsed.status == ParseStatus::Complete) {
            co_return connection.parser.take_request();
        }
        if (parsed.status == ParseStatus::Error) {
            co_return status_for(connection.parser.error().value_or(ParseError::BadRequest));
        }

        std::error_code ec;
        const std::size_t n = connection.transport.read_some(read_buffer_, ec);
        if (would_block(ec)) {
            connection.idle = !started;
            // Usually Read; with TLS, a handshake may need to write first.
            const bool ready = co_await wait(connection, connection.transport.wants(), deadline);
            connection.idle = false;
            if (!ready) {
                co_return started ? ReadResult{Status::RequestTimeout} : ReadResult{Close{}};
            }
            continue;
        }
        if (ec && !is_disconnect(ec)) {
            report_error(config_, "read failed", ec.message());
        }
        if (ec || n == 0) {
            co_return Close{}; // The client closed, or the connection failed.
        }

        if (!started) {
            start_request();
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes to chars
        connection.input.append(reinterpret_cast<const char*>(read_buffer_.data()), n);
    }
}

Task<bool> EventLoop::send(Connection& connection, ResponseWriter writer, std::string method,
                           std::string target) {
    // Most responses fit in the socket's send buffer and go out without
    // waiting. The write deadline restarts after any progress, like a
    // blocking socket's send timeout.
    std::size_t written = 0;
    bool ok = true;
    for (;;) {
        std::optional<std::string> data;
        try {
            data = writer.next();
        } catch (...) {
            report_stream_failure(config_, writer, connection.transport.socket());
            ok = false;
            break;
        }
        if (!data) {
            break;
        }
        const auto bytes = std::as_bytes(std::span{*data});
        std::size_t block_written = 0;
        while (ok && block_written < bytes.size()) {
            std::error_code ec;
            // After would-block, a TLS write must be retried with the same
            // bytes, which this loop does.
            block_written += connection.transport.write_some(bytes.subspan(block_written), ec);
            if (!ec) {
                continue;
            }
            if (would_block(ec) && co_await wait(connection, connection.transport.wants(),
                                                 Clock::now() + config_.timeouts.write)) {
                continue;
            }
            if (!would_block(ec) && !is_disconnect(ec)) {
                report_error(config_, "write failed", ec.message());
            }
            ok = false; // Failed, or the client stopped reading.
        }
        written += block_written;
        if (!ok) {
            break;
        }
    }

    log_access(config_, method, target, writer.status(), written,
               std::chrono::duration_cast<std::chrono::microseconds>(
                   Clock::now() - connection.request_started_at));
    co_return ok;
}

Task<> EventLoop::linger(Connection& connection) {
    // close_notify (with TLS) and FIN; then the input is discarded from the
    // socket, not decrypted.
    connection.transport.shutdown_write();
    const auto deadline = Clock::now() + linger_timeout;
    std::size_t drained = 0;
    while (drained < linger_max_bytes) {
        std::error_code ec;
        const std::size_t n = connection.transport.socket().read_some(read_buffer_, ec);
        if (would_block(ec)) {
            if (!co_await wait(connection, Interest::Read, deadline)) {
                co_return; // The client never closed its side.
            }
            continue;
        }
        if (ec || n == 0) {
            co_return; // Closed, or gone.
        }
        drained += n;
    }
}

// NOLINTEND(cppcoreguidelines-avoid-reference-coroutine-parameters)

} // namespace http::detail
