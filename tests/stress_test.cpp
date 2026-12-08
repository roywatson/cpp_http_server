// Stress tests: many client threads with a random mix of well-behaved and
// hostile behaviour against both I/O models. Every valid request must get the
// right answer, whatever the other clients do, and the server must stay
// responsive and stop cleanly. Under TSan these double as race detectors.

#include "http/server.hpp"
#include "support/http_client.hpp"
#include "support/net.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

using http::IoModel;
using http::Request;
using http::Response;
using http::Router;
using http::Socket;
using http::Status;
using http::test::ClientResponse;
using http::test::connect_client;
using http::test::read_response;
using http::test::RunningServer;
using http::test::test_config;
using http::test::write_string;

using namespace std::chrono_literals;

namespace {

Router stress_router() {
    Router router;
    router.get("/hello", [](const Request&) { return Response::text(Status::Ok, "hello"); });
    router.post("/echo",
                [](const Request& request) { return Response::text(Status::Ok, request.body); });
    return router;
}

/// What all the clients found, shared between their threads.
class Findings {
public:
    void answered() { answered_.fetch_add(1); }

    /// The server answered 503 because it was saturated.
    void overloaded() { overloaded_.fetch_add(1); }

    void fail(std::string message) {
        const std::scoped_lock lock{mutex_};
        if (failures_.size() < 20) { // Enough to diagnose; don't flood the output.
            failures_.push_back(std::move(message));
        }
        ++failure_count_;
    }

    [[nodiscard]] int answered_count() const { return answered_.load(); }

    [[nodiscard]] int overloaded_count() const { return overloaded_.load(); }

    [[nodiscard]] std::size_t failure_count() const {
        const std::scoped_lock lock{mutex_};
        return failure_count_;
    }

    [[nodiscard]] std::string report() const {
        const std::scoped_lock lock{mutex_};
        std::string out = std::format("{} answered, {} retried after 503\n", answered_.load(),
                                      overloaded_.load());
        for (const std::string& failure : failures_) {
            out += failure + "\n";
        }
        return out;
    }

private:
    std::atomic<int> answered_{0};
    std::atomic<int> overloaded_{0};
    mutable std::mutex mutex_;
    std::vector<std::string> failures_;
    std::size_t failure_count_{0};
};

/// A request and the body its response must carry.
struct Exchange {
    std::string request;
    std::string expected_body;
};

/// One client thread's behaviour. Each iteration picks one of several things
/// a client might do, from a seeded generator so a failure can be replayed.
class Client {
public:
    Client(std::uint16_t port, std::uint32_t seed, Findings& findings, bool server_may_stop)
        : port_{port}
        , random_{seed}
        , findings_{findings}
        , server_may_stop_{server_may_stop} {}

    void run_once() {
        const std::size_t behaviour = pick(0, 5);
        try {
            switch (behaviour) {
            case 0:
                keep_alive_session();
                break;
            case 1:
                pipelined();
                break;
            case 2:
                trickled();
                break;
            case 3:
                garbage();
                break;
            case 4:
                abandon();
                break;
            default:
                static_cast<void>(connect_client(port_)); // Connect and leave.
                break;
            }
        } catch (const std::exception& e) {
            // Connecting or writing failed. Expected only once the server
            // may be stopping.
            if (!server_may_stop_) {
                static constexpr std::array names{"keep-alive", "pipelined", "trickled",
                                                  "garbage",    "abandon",   "connect"};
                findings_.fail(
                    std::format("unexpected error ({}): {}", names.at(behaviour), e.what()));
            }
        }
    }

private:
    std::size_t pick(std::size_t low, std::size_t high) {
        return std::uniform_int_distribution<std::size_t>{low, high}(random_);
    }

    /// A GET, or a POST to /echo with a random body (sometimes large enough
    /// to take several reads).
    Exchange random_exchange(std::size_t max_body = 20000) {
        if (pick(0, 1) == 0) {
            return {"GET /hello HTTP/1.1\r\nHost: stress\r\n\r\n", "hello"};
        }
        const std::size_t small = std::min<std::size_t>(64, max_body);
        std::string body(pick(0, 1) == 0 || max_body <= small ? pick(0, small)
                                                              : pick(small + 1, max_body),
                         '\0');
        for (char& c : body) {
            c = static_cast<char>('a' + pick(0, 25));
        }
        std::string request =
            std::format("POST /echo HTTP/1.1\r\nHost: stress\r\nContent-Length: {}\r\n\r\n{}",
                        body.size(), body);
        return {std::move(request), std::move(body)};
    }

    /// Reads a response and checks it answers `exchange`. Returns it, or
    /// nothing if the connection closed first.
    std::optional<ClientResponse> receive(Socket& socket, std::string& buffer,
                                          const Exchange& exchange) {
        ClientResponse response;
        try {
            response = read_response(socket, buffer);
        } catch (const std::exception&) {
            return std::nullopt; // Closed, reset or timed out.
        }
        // "Too busy, try again": the thread pool's answer when its queue is
        // full, which slow sanitizer builds can reach. Like a request left
        // unanswered, it is retried; only one without its Retry-After and
        // Connection: close is wrong.
        if (response.status == 503 && response.headers.contains("Retry-After") &&
            closing(response)) {
            findings_.overloaded();
            return std::nullopt;
        }
        if (response.status != 200 || response.body != exchange.expected_body) {
            findings_.fail(std::format("wrong response: status {}, {}-byte body, expected {} bytes",
                                       response.status, response.body.size(),
                                       exchange.expected_body.size()));
        }
        findings_.answered();
        return response;
    }

    /// Writes the request and reads the response; nothing if the connection
    /// failed on the way.
    std::optional<ClientResponse> send(Socket& socket, std::string& buffer,
                                       const Exchange& exchange) {
        try {
            write_string(socket, exchange.request);
        } catch (const std::system_error&) {
            return std::nullopt; // Broken pipe or reset.
        }
        return receive(socket, buffer, exchange);
    }

    static bool closing(const ClientResponse& response) {
        return response.headers.get("Connection") == "close";
    }

    // A request whose connection closes before it is answered is sent
    // again on a new connection, as real clients do: the server may close
    // an idle keep-alive connection just as the next request is on its way
    // (the thread pool does when every worker is busy), and RFC 9112
    // (section 9.3.2) expects clients to retry. A 503 from a saturated
    // server is retried the same way. Only `max_attempts` failures in a row
    // count as a lost request. A wrong answer always fails.
    static constexpr int max_attempts = 4;

    /// Several requests, one after another, on one connection.
    void keep_alive_session() {
        Socket socket = connect_client(port_);
        std::string buffer;
        const std::size_t count = pick(1, 5);
        for (std::size_t i = 0; i < count; ++i) {
            const Exchange exchange = random_exchange();
            std::optional<ClientResponse> response = send(socket, buffer, exchange);
            for (int attempt = 1; !response && attempt < max_attempts; ++attempt) {
                socket = connect_client(port_);
                buffer.clear();
                response = send(socket, buffer, exchange);
            }
            if (!response) {
                fail_unless_stopping("a keep-alive request went unanswered");
                return;
            }
            if (closing(*response)) {
                socket = connect_client(port_); // Carry on, on a new connection.
                buffer.clear();
            }
        }
    }

    /// Writes `exchanges` in one go, then reads responses in order until all
    /// are answered or the connection closes. Returns how many were answered.
    std::size_t pipeline(std::span<const Exchange> exchanges) {
        Socket socket = connect_client(port_);
        std::string all;
        for (const Exchange& exchange : exchanges) {
            all += exchange.request;
        }
        // From another thread: the server stops reading while its responses
        // wait to be read, so writing everything first could deadlock.
        const std::jthread writer{[&socket, &all] {
            try {
                write_string(socket, all);
            } catch (const std::exception&) {
                return; // The server closed early; the reader sees that.
            }
        }};
        std::string buffer;
        std::size_t answered = 0;
        for (const Exchange& exchange : exchanges) {
            const std::optional<ClientResponse> response = receive(socket, buffer, exchange);
            if (!response) {
                break;
            }
            ++answered;
            if (closing(*response)) {
                break; // The rest won't be answered on this connection.
            }
        }
        // Unblocks a writer still waiting on a server that stopped reading.
        socket.shutdown(http::ShutdownMode::Both);
        return answered;
    }

    /// Several requests in one write; the responses must come back in order.
    /// Those left unanswered when a connection closes are sent again.
    void pipelined() {
        std::vector<Exchange> exchanges(pick(2, 10));
        for (Exchange& exchange : exchanges) {
            exchange = random_exchange();
        }
        std::span<const Exchange> remaining{exchanges};
        int failures = 0;
        while (!remaining.empty()) {
            const std::size_t answered = pipeline(remaining);
            if (answered == 0 && ++failures == max_attempts) {
                fail_unless_stopping("a pipelined request went unanswered");
                return;
            }
            if (answered > 0) {
                failures = 0;
            }
            remaining = remaining.subspan(answered);
        }
    }

    /// Writes `request` a few bytes at a time, then reads the response.
    std::optional<ClientResponse> trickle(const Exchange& exchange) {
        Socket socket = connect_client(port_);
        const std::string_view request = exchange.request;
        try {
            for (std::size_t sent = 0; sent < request.size();) {
                const std::size_t n = std::min(pick(1, 16), request.size() - sent);
                write_string(socket, request.substr(sent, n));
                sent += n;
            }
        } catch (const std::system_error&) {
            return std::nullopt;
        }
        std::string buffer;
        return receive(socket, buffer, exchange);
    }

    /// One request written a few bytes at a time.
    void trickled() {
        // A small request: a large one sent a few bytes at a time could
        // rightly run into the server's request timeout in slow builds.
        const Exchange exchange = random_exchange(256);
        for (int attempt = 0; attempt < max_attempts; ++attempt) {
            if (trickle(exchange)) {
                return;
            }
        }
        fail_unless_stopping("a trickled request went unanswered");
    }

    /// Random bytes that can't be a request. The server must answer with an
    /// error or close; either way it must not crash or hang.
    void garbage() {
        Socket socket = connect_client(port_);
        std::string junk(pick(1, 300), '\0');
        for (char& c : junk) {
            c = static_cast<char>(pick(0, 255));
        }
        // A control character first, so it can't start a valid method.
        write_string(socket, "\x01" + junk + "\r\n\r\n");
        std::string buffer;
        try {
            const ClientResponse response = read_response(socket, buffer);
            if (response.status < 400) {
                findings_.fail(std::format("garbage got status {}", response.status));
            }
        } catch (const std::exception&) {
            return; // Closed without a response: also fine.
        }
    }

    /// Part of a request, then gone: sometimes a FIN, sometimes a reset.
    void abandon() {
        Socket socket = connect_client(port_);
        const Exchange exchange = random_exchange();
        write_string(socket, std::string_view{exchange.request}.substr(
                                 0, pick(0, exchange.request.size() - 1)));
        if (pick(0, 1) == 0) {
            // A zero linger time makes close() send RST instead of FIN.
            const linger reset{.l_onoff = 1, .l_linger = 0};
            static_cast<void>(
                ::setsockopt(socket.native_handle(), SOL_SOCKET, SO_LINGER, &reset, sizeof reset));
        }
    }

    void fail_unless_stopping(std::string_view message) {
        if (!server_may_stop_) {
            findings_.fail(std::string{message});
        }
    }

    std::uint16_t port_;
    std::mt19937 random_;
    Findings& findings_;
    bool server_may_stop_;
};

} // namespace

TEST_CASE("Server answers every valid request under a mix of hostile clients", "[server][stress]") {
    const IoModel io = GENERATE(IoModel::Threads, IoModel::Events);
    CAPTURE(io);
    constexpr int clients = 8;
    // Each client stops after this many iterations or this long, whichever
    // comes first: sanitizer builds are much slower (GCC's ASan by about
    // 10 ms a request), and should do less rather than time out.
    constexpr int max_iterations = 250;
    constexpr auto max_duration = 1500ms;

    RunningServer server{test_config(io), stress_router()};
    Findings findings;
    std::atomic<int> iterations{0};
    {
        const auto deadline = std::chrono::steady_clock::now() + max_duration;
        std::vector<std::jthread> threads;
        threads.reserve(clients);
        for (int i = 0; i < clients; ++i) {
            threads.emplace_back([&, seed = static_cast<std::uint32_t>(i)] {
                Client client{server.port(), seed, findings, false};
                for (int n = 0; n < max_iterations && std::chrono::steady_clock::now() < deadline;
                     ++n) {
                    client.run_once();
                    iterations.fetch_add(1);
                }
            });
        }
    }

    INFO(findings.report());
    INFO(std::format("{} iterations, {} responses", iterations.load(), findings.answered_count()));
    CHECK(findings.failure_count() == 0);
    // Most iterations send valid requests, several on average, so far fewer
    // responses than iterations means requests were silently lost.
    CHECK(findings.answered_count() > iterations.load() / 2);

    // Still responsive afterwards.
    const auto start = std::chrono::steady_clock::now();
    Socket client = connect_client(server.port());
    std::string buffer;
    write_string(client, "GET /hello HTTP/1.1\r\nHost: stress\r\n\r\n");
    CHECK(read_response(client, buffer).status == 200);
    CHECK(std::chrono::steady_clock::now() - start < 1s);
}

TEST_CASE("Server stops promptly while clients keep it busy", "[server][stress][shutdown]") {
    const IoModel io = GENERATE(IoModel::Threads, IoModel::Events);
    CAPTURE(io);
    constexpr int clients = 8;

    RunningServer server{test_config(io), stress_router()};
    Findings findings;
    std::atomic<bool> done{false};
    std::vector<std::jthread> threads;
    threads.reserve(clients);
    for (int i = 0; i < clients; ++i) {
        threads.emplace_back([&, seed = static_cast<std::uint32_t>(100 + i)] {
            // Responses must still be right while stopping; failing to
            // connect or being cut off is expected.
            Client client{server.port(), seed, findings, true};
            while (!done.load()) {
                client.run_once();
                // Busy, but not flat out: unthrottled, the clients open
                // connections so fast that their closed sockets, held in
                // TIME_WAIT for 30 s on macOS, exhaust the ephemeral ports
                // and make later tests fail to connect.
                std::this_thread::sleep_for(1ms);
            }
        });
    }

    std::this_thread::sleep_for(300ms);
    const auto start = std::chrono::steady_clock::now();
    server.stop(); // Returns once run() has.
    const auto stop_time = std::chrono::steady_clock::now() - start;
    done.store(true);
    threads.clear(); // Joins the clients.

    INFO(findings.report());
    CHECK(findings.failure_count() == 0);
    CHECK(findings.answered_count() > 0);
    // In-flight requests finish within the request and write timeouts (2 s
    // in tests); idle connections close within about 50 ms.
    CHECK(stop_time < 3s);
}
