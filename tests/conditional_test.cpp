#include "http/conditional.hpp"
#include "http/http_date.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using http::EntityTag;
using http::evaluate_preconditions;
using http::Method;
using http::Precondition;
using http::Request;
using http::Validators;

namespace chrono = std::chrono;

namespace {

constexpr chrono::sys_seconds modified{chrono::seconds{784111777}}; // Sun, 06 Nov 1994 08:49:37 GMT

/// The resource's current validators: tag "v2", modified at `modified`.
Validators current() {
    return Validators{
        .etag = EntityTag{.opaque = "v2", .weak = false},
        .last_modified = modified,
    };
}

/// Evaluates a request with the given method and headers against `current`.
Precondition evaluate(Method method,
                      const std::vector<std::pair<std::string, std::string>>& headers,
                      const Validators& validators = current()) {
    Request request;
    request.method = method;
    for (const auto& [name, value] : headers) {
        request.headers.add(name, value);
    }
    return evaluate_preconditions(request, validators);
}

Precondition get(const std::vector<std::pair<std::string, std::string>>& headers,
                 const Validators& validators = current()) {
    return evaluate(Method::Get, headers, validators);
}

std::string date(chrono::sys_seconds time) {
    return http::format_http_date(time);
}

} // namespace

// ---- Entity tags ------------------------------------------------------------

TEST_CASE("EntityTag formats and parses strong and weak tags", "[conditional]") {
    CHECK(EntityTag{.opaque = "abc", .weak = false}.to_string() == "\"abc\"");
    CHECK(EntityTag{.opaque = "abc", .weak = true}.to_string() == "W/\"abc\"");
    CHECK(EntityTag{.opaque = "", .weak = false}.to_string() == "\"\"");

    CHECK(EntityTag::parse("\"abc\"") == EntityTag{.opaque = "abc", .weak = false});
    CHECK(EntityTag::parse(" W/\"abc\" ") == EntityTag{.opaque = "abc", .weak = true});
    CHECK(EntityTag::parse("\"\"") == EntityTag{.opaque = "", .weak = false});

    CHECK_FALSE(EntityTag::parse("abc"));       // Unquoted.
    CHECK_FALSE(EntityTag::parse("w/\"abc\"")); // The prefix is case-sensitive.
    CHECK_FALSE(EntityTag::parse("\"abc"));
    CHECK_FALSE(EntityTag::parse("\"a b\"")); // No spaces inside.
    CHECK_FALSE(EntityTag::parse("\"abc\" x"));
    CHECK_FALSE(EntityTag::parse("\"a\", \"b\"")); // One tag, not a list.
}

TEST_CASE("Strong and weak comparison follow RFC 9110", "[conditional]") {
    // The table in RFC 9110, section 8.8.3.2.
    const EntityTag weak1{.opaque = "1", .weak = true};
    const EntityTag weak2{.opaque = "2", .weak = true};
    const EntityTag strong1{.opaque = "1", .weak = false};

    CHECK_FALSE(strong_match(weak1, weak1));
    CHECK(weak_match(weak1, weak1));
    CHECK_FALSE(strong_match(weak1, weak2));
    CHECK_FALSE(weak_match(weak1, weak2));
    CHECK_FALSE(strong_match(weak1, strong1));
    CHECK(weak_match(weak1, strong1));
    CHECK(strong_match(strong1, strong1));
    CHECK(weak_match(strong1, strong1));
}

// ---- If-None-Match and If-Modified-Since (cache revalidation) -------------

TEST_CASE("No conditional headers: proceed", "[conditional]") {
    CHECK(get({}) == Precondition::Proceed);
    CHECK(get({}, Validators{}) == Precondition::Proceed);
}

TEST_CASE("If-None-Match answers 304 when a listed tag matches", "[conditional]") {
    CHECK(get({{"If-None-Match", "\"v2\""}}) == Precondition::NotModified);
    CHECK(get({{"If-None-Match", "\"v1\", \"v2\""}}) == Precondition::NotModified);
    CHECK(get({{"If-None-Match", "W/\"v2\""}}) == Precondition::NotModified); // Weak comparison.
    CHECK(get({{"If-None-Match", "*"}}) == Precondition::NotModified);
    CHECK(evaluate(Method::Head, {{"If-None-Match", "\"v2\""}}) == Precondition::NotModified);

    SECTION("across several header lines") {
        CHECK(get({{"If-None-Match", "\"v1\""}, {"if-none-match", "\"v2\""}}) ==
              Precondition::NotModified);
    }
    SECTION("with empty list elements") {
        CHECK(get({{"If-None-Match", ", \"v1\" ,, \"v2\","}}) == Precondition::NotModified);
    }
}

TEST_CASE("If-None-Match proceeds when no tag matches", "[conditional]") {
    CHECK(get({{"If-None-Match", "\"v1\""}}) == Precondition::Proceed);
    CHECK(get({{"If-None-Match", "\"V2\""}}) == Precondition::Proceed); // Tags are case-sensitive.
    CHECK(get({{"If-None-Match", "\"v2\""}}, Validators{}) == Precondition::Proceed);
}

TEST_CASE("A malformed If-None-Match never produces a 304", "[conditional]") {
    for (const std::string_view value :
         {R"(v2)", R"("v2)", R"("v2" "v1")", R"("v2"; x)", R"()", R"(*, "v2")"}) {
        CAPTURE(value);
        CHECK(get({{"If-None-Match", std::string{value}}}) == Precondition::Proceed);
    }
}

TEST_CASE("If-None-Match fails other methods with 412", "[conditional]") {
    CHECK(evaluate(Method::Put, {{"If-None-Match", "*"}}) == Precondition::Failed);
    CHECK(evaluate(Method::Put, {{"If-None-Match", "\"v1\""}}) == Precondition::Proceed);
}

TEST_CASE("If-Modified-Since answers 304 unless modified since", "[conditional]") {
    CHECK(get({{"If-Modified-Since", date(modified)}}) == Precondition::NotModified);
    CHECK(get({{"If-Modified-Since", date(modified + chrono::hours{1})}}) ==
          Precondition::NotModified);
    CHECK(get({{"If-Modified-Since", date(modified - chrono::seconds{1})}}) ==
          Precondition::Proceed);
    // The obsolete formats count too.
    CHECK(get({{"If-Modified-Since", "Sun Nov  6 08:49:37 1994"}}) == Precondition::NotModified);
}

TEST_CASE("If-Modified-Since is ignored when it can't be trusted", "[conditional]") {
    const auto now = chrono::floor<chrono::seconds>(chrono::system_clock::now());

    SECTION("not a date") {
        CHECK(get({{"If-Modified-Since", "yesterday"}}) == Precondition::Proceed);
    }
    SECTION("in the future") {
        CHECK(get({{"If-Modified-Since", date(now + chrono::days{1})}}) == Precondition::Proceed);
    }
    SECTION("sent twice") {
        CHECK(get({{"If-Modified-Since", date(modified)}, {"If-Modified-Since", date(modified)}}) ==
              Precondition::Proceed);
    }
    SECTION("not GET or HEAD") {
        CHECK(evaluate(Method::Post, {{"If-Modified-Since", date(modified)}}) ==
              Precondition::Proceed);
    }
    SECTION("no Last-Modified to compare with") {
        CHECK(get({{"If-Modified-Since", date(modified)}},
                  Validators{.etag = current().etag, .last_modified = std::nullopt}) ==
              Precondition::Proceed);
    }
}

TEST_CASE("If-None-Match takes precedence over If-Modified-Since", "[conditional]") {
    // A client that sends both expects the tag to decide (RFC 9110, 13.1.3).
    CHECK(get({{"If-None-Match", "\"v1\""}, {"If-Modified-Since", date(modified)}}) ==
          Precondition::Proceed);
    CHECK(get({{"If-None-Match", "\"v2\""},
               {"If-Modified-Since", date(modified - chrono::days{1})}}) ==
          Precondition::NotModified);
}

// ---- If-Match and If-Unmodified-Since (preconditions) ---------------------

TEST_CASE("If-Match passes only on a strong match", "[conditional]") {
    CHECK(get({{"If-Match", "\"v2\""}}) == Precondition::Proceed);
    CHECK(get({{"If-Match", "\"v1\", \"v2\""}}) == Precondition::Proceed);
    CHECK(get({{"If-Match", "*"}}) == Precondition::Proceed);

    CHECK(get({{"If-Match", "\"v1\""}}) == Precondition::Failed);
    CHECK(get({{"If-Match", "W/\"v2\""}}) == Precondition::Failed); // Strong comparison.
    CHECK(get({{"If-Match", "\"v2\""}}, Validators{}) == Precondition::Failed);
    CHECK(get({{"If-Match", "garbage"}}) == Precondition::Failed);
}

TEST_CASE("If-Unmodified-Since fails when modified since", "[conditional]") {
    CHECK(get({{"If-Unmodified-Since", date(modified)}}) == Precondition::Proceed);
    CHECK(get({{"If-Unmodified-Since", date(modified - chrono::seconds{1})}}) ==
          Precondition::Failed);
    // Can't be shown to hold without a modification date.
    CHECK(get({{"If-Unmodified-Since", date(modified)}},
              Validators{.etag = current().etag, .last_modified = std::nullopt}) ==
          Precondition::Failed);
    // An invalid date is ignored.
    CHECK(get({{"If-Unmodified-Since", "soon"}}) == Precondition::Proceed);
}

TEST_CASE("If-Match takes precedence over If-Unmodified-Since", "[conditional]") {
    CHECK(
        get({{"If-Match", "\"v2\""}, {"If-Unmodified-Since", date(modified - chrono::days{1})}}) ==
        Precondition::Proceed);
}

TEST_CASE("A failed precondition outranks a 304", "[conditional]") {
    CHECK(get({{"If-Match", "\"v1\""}, {"If-None-Match", "\"v2\""}}) == Precondition::Failed);
}
