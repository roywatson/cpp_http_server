// Fuzzes the URL helpers: percent-decoding, percent-encoding and query
// parsing, with properties that must hold for any input.

#include "check.hpp"

#include "http/url.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace {

using http::fuzz::check;

[[nodiscard]] bool is_hex(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
}

/// What percent_encode_path() may leave as is: RFC 3986 unreserved
/// characters and '/'.
[[nodiscard]] bool is_plain(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~' || c == '/';
}

} // namespace

// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer's entry point
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): libFuzzer's interface
    const std::string_view input{reinterpret_cast<const char*>(data), size};

    // Encoding only uses plain characters and %XX escapes, and decoding
    // undoes it exactly.
    const std::string encoded = http::percent_encode_path(input);
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '%') {
            check(i + 2 < encoded.size() && is_hex(encoded[i + 1]) && is_hex(encoded[i + 2]),
                  "an escape is '%' and two uppercase hex digits");
            i += 2;
        } else {
            check(is_plain(encoded[i]), "unescaped characters are unreserved or '/'");
        }
    }
    check(http::percent_decode(encoded, http::UrlComponent::Path) == std::string{input},
          "decoding an encoded path gives it back");

    // In a query '+' means a space; '%2B' is still a literal '+'. So decoding
    // as a query is decoding as a path after turning each raw '+' into ' '.
    std::string plus_as_space{input};
    std::ranges::replace(plus_as_space, '+', ' ');
    check(http::percent_decode(input, http::UrlComponent::Query) ==
              http::percent_decode(plus_as_space, http::UrlComponent::Path),
          "query decoding is path decoding with '+' as space");

    // Query parsing fails exactly when some escape is invalid, which path
    // decoding of the whole string also detects.
    const auto params = http::parse_query(input);
    check(params.has_value() == http::percent_decode(input, http::UrlComponent::Path).has_value(),
          "parse_query fails only on invalid escapes");
    return 0;
}
