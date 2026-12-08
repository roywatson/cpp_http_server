#include "http/version.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>

TEST_CASE("version() is a MAJOR.MINOR.PATCH string", "[version]") {
    const std::string version{http::version()};

    REQUIRE_THAT(version, Catch::Matchers::Matches(R"(\d+\.\d+\.\d+)"));
}
