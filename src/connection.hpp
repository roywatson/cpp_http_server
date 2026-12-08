#pragma once

// Private to the library: serves one client connection for http::Server.

#include "http/request.hpp"
#include "http/request_parser.hpp"
#include "http/response.hpp"
#include "http/server.hpp"
#include "http/socket.hpp"
#include "http/thread_pool.hpp"
#include "transport.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>

namespace http::detail {

/// Passes `message` to config.on_error, if set. Never throws.
void report_error(const ServerConfig& config, std::string_view message) noexcept;

/// Reports "<context>: <detail>". Never throws, including while formatting.
void report_error(const ServerConfig& config, std::string_view context,
                  std::string_view detail) noexcept;

/// Errors that just mean the client went away; not worth reporting.
[[nodiscard]] bool is_disconnect(const std::error_code& ec) noexcept;

/// Encodes a response for sending, one block of bytes at a time: first the
/// status line and headers (with the body, if it is known up front), then,
/// for a streamed body, one block for each piece the stream produces, framed
/// as chunks for HTTP/1.1. Shared by both I/O models, which differ only in
/// how they wait for the socket.
class ResponseWriter {
public:
    /// `keep_alive` is the caller's decision. A streamed body sent to an
    /// HTTP/1.0 client can only be ended by closing the connection, which
    /// overrides it: see keep_alive().
    ResponseWriter(Response response, bool keep_alive, bool head_only, Version version,
                   const ServerConfig& config);

    /// Whether the connection stays open after this response. Final once
    /// the writer is constructed, and sent in the Connection header.
    [[nodiscard]] bool keep_alive() const noexcept { return keep_alive_; }

    /// The status sent, for the access log. A response with an invalid
    /// header is replaced by a 500 when the head is encoded.
    [[nodiscard]] Status status() const noexcept { return response_.status; }

    [[nodiscard]] Framing framing() const noexcept { return framing_; }

    /// The next bytes to send, or nullopt once the response is complete.
    /// After the first call, which encodes the head, this runs the body
    /// stream and throws whatever it throws. The head is already out by
    /// then, so the caller can only abandon the connection.
    [[nodiscard]] std::optional<std::string> next();

private:
    [[nodiscard]] std::string encode_head();

    Response response_;
    const ServerConfig* config_;
    Framing framing_{Framing::ContentLength};
    bool keep_alive_;
    bool head_only_;
    bool head_sent_ = false;
    bool done_ = false;
};

/// Reports the exception being handled, thrown by `writer`'s body stream,
/// and makes sure the client can tell the response is incomplete. A chunked
/// body is incomplete without its last chunk, so closing is enough. A
/// close-delimited one (HTTP/1.0) would look complete, so `socket` is set to
/// be reset when it closes. Call only from a catch handler. Never throws.
void report_stream_failure(const ServerConfig& config, const ResponseWriter& writer,
                           Socket& socket) noexcept;

/// The 503 sent to a connection the server has no room for.
[[nodiscard]] std::string service_unavailable_response();

/// Calls config.on_access, if set.
void log_access(const ServerConfig& config, std::string_view method, std::string_view target,
                Status status, std::size_t bytes_sent, std::chrono::microseconds duration);

/// How long a closing connection waits for the client to finish sending,
/// and how much of its input is discarded before giving up. See
/// Connection::close_gracefully().
inline constexpr std::chrono::milliseconds linger_timeout{1000};
inline constexpr std::size_t linger_max_bytes = std::size_t{64} * 1024;

/// Serves requests on one connection until it should close: keep-alive,
/// pipelining, timeouts and graceful close.
class Connection {
public:
    /// `pool` is the pool this connection runs on; its queue length drives
    /// load shedding (see serve_requests()). With config.tls, the connection
    /// is served over TLS. Throws TlsError or std::bad_alloc if the TLS
    /// session can't be created.
    Connection(Socket socket, const Router& router, const ServerConfig& config,
               const ThreadPool& pool);

    /// Serves the connection to completion. Stop requests close idle
    /// connections at once and make busy ones close after their current
    /// response. Never throws: errors are reported through config.on_error.
    void serve(const std::stop_token& stop) noexcept;

private:
    using Clock = std::chrono::steady_clock;

    /// The connection should close without a response.
    struct Close {};

    /// What reading the next request produced: a request, an error status to
    /// answer with before closing, or a reason to close silently.
    using ReadResult = std::variant<Request, Status, Close>;

    /// The result of one read from the socket.
    enum class Received { Data, TimedOut, Closed };

    void serve_requests(const std::stop_token& stop);
    [[nodiscard]] ReadResult read_request(const std::stop_token& stop);
    /// Whether a connection waiting for its next request should close now:
    /// the server is stopping, or other connections need the worker.
    [[nodiscard]] bool should_give_up_idle(const std::stop_token& stop) const noexcept;
    /// Parses what is buffered: a result if a request (or an error) is
    /// complete, nullopt if more input is needed.
    [[nodiscard]] std::optional<ReadResult> try_parse();
    /// Reads into the buffer, waiting at most `timeout`.
    [[nodiscard]] Received receive(std::chrono::milliseconds timeout);
    /// Sends everything `writer` produces. Returns false if the connection
    /// failed or the body stream threw.
    [[nodiscard]] bool send(ResponseWriter& writer, std::size_t& bytes_sent);
    void log_access(std::string_view method, std::string_view target, Status status,
                    std::size_t bytes_sent) const;
    void close_gracefully() noexcept;

    Transport transport_;
    const Router& router_;
    const ServerConfig& config_;
    const ThreadPool& pool_;
    RequestParser parser_;
    std::string buffer_;
    std::array<std::byte, 8192> chunk_{};
    Clock::time_point request_started_;
};

} // namespace http::detail
