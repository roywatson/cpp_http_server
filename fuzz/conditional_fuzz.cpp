// Fuzzes the parsers behind conditional requests: HTTP dates, entity tags
// and the If-* headers, with properties that must hold for any input.
//
// Input: the first byte picks the header to send; the rest is its value.

#include "check.hpp"

#include "http/conditional.hpp"
#include "http/http_date.hpp"
#include "http/request.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace {

using http::fuzz::check;

constexpr std::array<std::string_view, 4> headers{"If-Match", "If-None-Match",
                                                  "If-Modified-Since", "If-Unmodified-Since"};

/// Whether `value` lists the tag "v2" (in either strength) or is "*".
/// Matching can only succeed if one of these appears in the text.
[[nodiscard]] bool could_match(std::string_view value) {
    return value.find("\"v2\"") != std::string_view::npos ||
           value.find('*') != std::string_view::npos;
}

} // namespace

// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer's entry point
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::span input{data, size};
    if (input.empty()) {
        return 0;
    }
    const std::string_view header = headers.at(input.front() % headers.size());
    const auto rest = input.subspan(1);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes as chars
    const std::string_view value{reinterpret_cast<const char*>(rest.data()), rest.size()};

    // A date that parses formats as an IMF-fixdate that parses back to it.
    if (const auto date = http::parse_http_date(value)) {
        const std::string formatted = http::format_http_date(*date);
        check(formatted.size() == 29, "an IMF-fixdate is 29 characters");
        check(http::parse_http_date(formatted) == date, "a formatted date parses back");
    }

    // A tag that parses formats as itself.
    if (const auto tag = http::EntityTag::parse(value)) {
        check(http::EntityTag::parse(tag->to_string()) == tag, "a formatted tag parses back");
    }

    // Evaluating a request never fails, and only the right tag can match.
    http::Request request;
    request.headers.add(std::string{header}, std::string{value});
    const http::Validators current{
        .etag = http::EntityTag{.opaque = "v2", .weak = false},
        .last_modified = std::chrono::sys_seconds{std::chrono::seconds{784111777}},
    };
    const http::Precondition result = http::evaluate_preconditions(request, current);
    if (header == "If-None-Match") {
        check(result != http::Precondition::Failed, "If-None-Match on GET never fails");
        check(result == http::Precondition::Proceed || could_match(value),
              "304 only if the current tag or * is listed");
    } else if (header == "If-Match") {
        check(result != http::Precondition::NotModified, "If-Match never answers 304");
        check(result == http::Precondition::Failed || could_match(value),
              "If-Match passes only if the current tag or * is listed");
    } else if (header == "If-Modified-Since") {
        check(result != http::Precondition::Failed, "If-Modified-Since never fails");
        check(result == http::Precondition::Proceed || http::parse_http_date(value),
              "304 only for a valid date");
    } else {
        check(result != http::Precondition::NotModified, "If-Unmodified-Since never answers 304");
        check(result == http::Precondition::Proceed || http::parse_http_date(value),
              "412 only for a valid date");
    }
    return 0;
}
