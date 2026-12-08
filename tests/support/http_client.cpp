#include "support/http_client.hpp"

#include "support/net.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace http::test {

namespace {

using namespace std::chrono_literals;

/// Reads more bytes into `buffer`. Throws if the connection ends first.
void receive_more(const ByteReader& read, std::string& buffer) {
    std::array<std::byte, 4096> chunk{};
    std::error_code ec;
    const std::size_t n = read(chunk, ec);
    if (ec) {
        throw std::runtime_error("read failed: " + ec.message());
    }
    if (n == 0) {
        throw std::runtime_error("connection closed before a full response arrived");
    }
    const auto received = std::span{chunk}.first(n);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes to chars
    buffer.append(reinterpret_cast<const char*>(received.data()), received.size());
}

[[nodiscard]] std::size_t to_size(std::string_view text) {
    std::size_t value = 0;
    const auto [ptr, ec] =
        std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), value);
    if (ec != std::errc{}) {
        throw std::runtime_error("bad number in response: " + std::string{text});
    }
    return value;
}

/// Reads up to and including the next CRLF, returning the line without it.
[[nodiscard]] std::string read_line(const ByteReader& read, std::string& buffer) {
    std::size_t end = 0;
    while ((end = buffer.find("\r\n")) == std::string::npos) {
        receive_more(read, buffer);
    }
    std::string line = buffer.substr(0, end);
    buffer.erase(0, end + 2);
    return line;
}

/// Reads a chunked body, including its trailer section, into `response`.
void read_chunked_body(const ByteReader& read, std::string& buffer, ClientResponse& response) {
    for (;;) {
        const std::string size_line = read_line(read, buffer);
        std::size_t size = 0;
        const auto [ptr, ec] = std::from_chars(std::to_address(size_line.begin()),
                                               std::to_address(size_line.end()), size, 16);
        if (ec != std::errc{}) {
            throw std::runtime_error("bad chunk size: " + size_line);
        }
        if (size == 0) {
            break;
        }
        while (buffer.size() < size + 2) {
            receive_more(read, buffer);
        }
        if (buffer.compare(size, 2, "\r\n") != 0) {
            throw std::runtime_error("chunk data not followed by CRLF");
        }
        response.body += buffer.substr(0, size);
        buffer.erase(0, size + 2);
        ++response.chunks;
    }
    while (!read_line(read, buffer).empty()) {
        // Trailer fields: ignored.
    }
}

} // namespace

ClientResponse read_response(const ByteReader& read, std::string& buffer, bool head_request) {
    std::size_t head_end = 0;
    while ((head_end = buffer.find("\r\n\r\n")) == std::string::npos) {
        receive_more(read, buffer);
    }

    const std::string head = buffer.substr(0, head_end);
    buffer.erase(0, head_end + 4);

    // Status line: "HTTP/1.1 200 OK"
    ClientResponse response;
    const auto line_end = head.find("\r\n");
    const std::string_view status_line = std::string_view{head}.substr(0, line_end);
    if (!status_line.starts_with("HTTP/1.1 ") || status_line.size() < 12) {
        throw std::runtime_error("bad status line: " + std::string{status_line});
    }
    response.status = static_cast<int>(to_size(status_line.substr(9, 3)));

    std::string_view rest = line_end == std::string::npos
                                ? std::string_view{}
                                : std::string_view{head}.substr(line_end + 2);
    while (!rest.empty()) {
        const auto end = rest.find("\r\n");
        const std::string_view line = rest.substr(0, end);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            throw std::runtime_error("bad header line: " + std::string{line});
        }
        std::string_view value = line.substr(colon + 1);
        while (value.starts_with(' ')) {
            value.remove_prefix(1);
        }
        response.headers.add(std::string{line.substr(0, colon)}, std::string{value});
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 2);
    }

    if (response.headers.get("Transfer-Encoding") == "chunked") {
        if (!head_request) {
            read_chunked_body(read, buffer, response);
        }
        return response;
    }

    const auto length = response.headers.get("Content-Length");
    const std::size_t body_size = head_request || !length ? 0 : to_size(*length);
    while (buffer.size() < body_size) {
        receive_more(read, buffer);
    }
    response.body = buffer.substr(0, body_size);
    buffer.erase(0, body_size);
    return response;
}

ClientResponse read_response(Socket& socket, std::string& buffer, bool head_request) {
    return read_response([&socket](std::span<std::byte> chunk,
                                   std::error_code& ec) { return socket.read_some(chunk, ec); },
                         buffer, head_request);
}

Socket connect_client(std::uint16_t port) {
    Socket socket = connect_loopback(port);
    socket.set_receive_timeout(5s);
    return socket;
}

bool server_closed(Socket& socket) {
    std::array<std::byte, 256> chunk{};
    std::error_code ec;
    const std::size_t n = socket.read_some(chunk, ec);
    return (!ec && n == 0) || ec == std::errc::connection_reset;
}

RunningServer::RunningServer(ServerConfig config, Router router)
    : server_{std::move(config), std::move(router)}
    , thread_{[this] { server_.run(); }} {}

RunningServer::~RunningServer() {
    stop();
}

void RunningServer::stop() {
    server_.stop();
    if (thread_.joinable()) {
        thread_.join();
    }
}

ServerConfig test_config(IoModel io) {
    ServerConfig config;
    config.io = io;
    config.host = "127.0.0.1";
    config.port = 0;
    config.threads = 4;
    config.loops = 2; // More than one, so tests cover loops sharing the listener.
    config.queue_capacity = 16;
    config.timeouts = {.idle = 2s, .request = 2s, .write = 2s};
    return config;
}

} // namespace http::test
