#include "http/listener.hpp"
#include "support/net.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_predicate.hpp>

#include <system_error>

using http::Listener;
using http::Socket;
using http::test::connect_loopback;
using http::test::read_exactly;
using http::test::write_string;

TEST_CASE("Listener on port 0 is assigned an ephemeral port", "[listener]") {
    const Listener listener{"127.0.0.1", 0};

    CHECK(listener.port() != 0);
}

TEST_CASE("Listener accepts a connection and exchanges data", "[listener]") {
    Listener listener{"127.0.0.1", 0};
    Socket client = connect_loopback(listener.port());

    std::error_code ec;
    Socket server = listener.accept(ec);
    REQUIRE_FALSE(ec);
    REQUIRE(server.is_open());

    write_string(client, "request");
    CHECK(read_exactly(server, 7) == "request");

    write_string(server, "response");
    CHECK(read_exactly(client, 8) == "response");
}

TEST_CASE("Listener fails with address_in_use when the port is taken", "[listener]") {
    const Listener first{"127.0.0.1", 0};

    REQUIRE_THROWS_MATCHES(
        Listener("127.0.0.1", first.port()), std::system_error,
        Catch::Matchers::Predicate<std::system_error>(
            [](const std::system_error& e) { return e.code() == std::errc::address_in_use; },
            "error code is address_in_use"));
}
