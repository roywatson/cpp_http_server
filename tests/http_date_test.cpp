#include "http/http_date.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <optional>
#include <string_view>

using http::format_http_date;
using http::parse_http_date;

namespace chrono = std::chrono;

namespace {

// The example date from RFC 9110, section 5.6.7.
constexpr chrono::sys_seconds rfc_example{chrono::seconds{784111777}};

} // namespace

TEST_CASE("format_http_date produces an RFC 9110 IMF-fixdate", "[date]") {
    CHECK(format_http_date(rfc_example) == "Sun, 06 Nov 1994 08:49:37 GMT");

    // Fractions of a second are dropped, not rounded.
    CHECK(format_http_date(chrono::system_clock::time_point{rfc_example} +
                           chrono::milliseconds{999}) == "Sun, 06 Nov 1994 08:49:37 GMT");
}

TEST_CASE("parse_http_date accepts all three formats", "[date]") {
    CHECK(parse_http_date("Sun, 06 Nov 1994 08:49:37 GMT") == rfc_example);
    CHECK(parse_http_date("Sunday, 06-Nov-94 08:49:37 GMT") == rfc_example);
    CHECK(parse_http_date("Sun Nov  6 08:49:37 1994") == rfc_example);
    CHECK(parse_http_date("Sun Nov 16 08:49:37 1994") == rfc_example + chrono::days{10});
}

TEST_CASE("parse_http_date reads what format_http_date writes", "[date]") {
    const auto now = chrono::floor<chrono::seconds>(chrono::system_clock::now());
    CHECK(parse_http_date(format_http_date(now)) == now);
    CHECK(parse_http_date(format_http_date(chrono::sys_seconds{})) == chrono::sys_seconds{});
}

TEST_CASE("parse_http_date ignores surrounding whitespace", "[date]") {
    CHECK(parse_http_date("  Sun, 06 Nov 1994 08:49:37 GMT\t") == rfc_example);
}

TEST_CASE("parse_http_date puts two-digit years within 50 years from now", "[date]") {
    const chrono::year_month_day today{chrono::floor<chrono::days>(chrono::system_clock::now())};
    const int this_year = static_cast<int>(today.year());

    // Years more than 50 years ahead are taken to be in the past century.
    const auto year_of = [](chrono::sys_seconds time) {
        return static_cast<int>(chrono::year_month_day{chrono::floor<chrono::days>(time)}.year());
    };
    const auto parsed_year = [&](int two_digits) {
        const auto time =
            parse_http_date(std::format("Monday, 01-Jan-{:02} 00:00:00 GMT", two_digits));
        REQUIRE(time);
        return year_of(*time);
    };
    for (int two_digits = 0; two_digits < 100; ++two_digits) {
        CAPTURE(two_digits);
        const int year = parsed_year(two_digits);
        CHECK(year % 100 == two_digits);
        CHECK(year <= this_year + 50);
        CHECK(year > this_year - 50);
    }
}

TEST_CASE("parse_http_date refuses malformed and impossible dates", "[date]") {
    const auto invalid = [](std::string_view text) {
        CAPTURE(text);
        CHECK_FALSE(parse_http_date(text));
    };
    invalid("");
    invalid("yesterday");
    invalid("Sun, 06 Nov 1994 08:49:37");       // No zone.
    invalid("Sun, 06 Nov 1994 08:49:37 UTC");   // Only "GMT".
    invalid("Sun, 6 Nov 1994 08:49:37 GMT");    // Two-digit day.
    invalid("sun, 06 nov 1994 08:49:37 GMT");   // Names are case-sensitive.
    invalid("Sun, 06 Nov 94 08:49:37 GMT");     // Four-digit year.
    invalid("Sun, 06 Nov 1994 08:49:37 GMT x"); // Trailing text.
    invalid("Sun, 31 Feb 1994 08:49:37 GMT");   // No such day.
    invalid("Sun, 00 Nov 1994 08:49:37 GMT");
    invalid("Sun, 06 Nov 1994 24:00:00 GMT"); // Hour out of range.
    invalid("Sun, 06 Nov 1994 08:60:00 GMT"); // Minute out of range.
    invalid("Sun, 06 Nov 1994 23:59:60 GMT"); // Leap seconds aren't used.
    invalid("Sun, 06 Nov 1994 8:49:37 GMT");
    invalid("Sunday, 06 Nov 1994 08:49:37 GMT"); // Long name, short format.
    invalid("Sun, 06-Nov-94 08:49:37 GMT");      // Short name, RFC 850 format.
    invalid("Sun Nov 6 08:49:37 1994");          // asctime pads the day with a space.
    invalid("Sun Nov  6 08:49:37 1994 GMT");
}
