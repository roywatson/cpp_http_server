#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace http {

/// Which part of a URL is being decoded. The rules differ only in how '+' is
/// treated.
enum class UrlComponent {
    Path,  ///< '+' is a literal plus sign.
    Query, ///< '+' means a space (application/x-www-form-urlencoded).
};

/// Decodes %XX escapes. Returns nullopt if an escape is truncated or isn't
/// valid hex.
[[nodiscard]] std::optional<std::string> percent_decode(std::string_view input,
                                                        UrlComponent component);

/// Percent-encodes a decoded path for use in a URL, e.g. in a Location
/// header. Unreserved characters (RFC 3986) and '/' are kept; everything
/// else, including spaces and non-ASCII bytes, becomes %XX.
[[nodiscard]] std::string percent_encode_path(std::string_view path);

struct QueryParam {
    std::string name;
    std::string value;

    friend bool operator==(const QueryParam&, const QueryParam&) = default;
};

/// Splits a query string (the part after '?') into decoded name/value pairs,
/// in order. A parameter with no '=' gets an empty value, and empty pieces
/// (as in "a=1&&b=2") are skipped. Returns nullopt if any escape is invalid.
[[nodiscard]] std::optional<std::vector<QueryParam>> parse_query(std::string_view query);

} // namespace http
