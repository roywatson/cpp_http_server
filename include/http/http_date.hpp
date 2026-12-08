#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace http {

/// Formats a time as an RFC 9110 IMF-fixdate, e.g.
/// "Sun, 06 Nov 1994 08:49:37 GMT". Fractions of a second are dropped.
[[nodiscard]] std::string format_http_date(std::chrono::sys_seconds time);

/// As above, for a time from system_clock::now() or similar.
[[nodiscard]] std::string format_http_date(std::chrono::system_clock::time_point time);

/// Parses an HTTP-date (RFC 9110, section 5.6.7). Recipients must accept all
/// three formats, though only the first is sent today:
///
///     Sun, 06 Nov 1994 08:49:37 GMT    IMF-fixdate
///     Sunday, 06-Nov-94 08:49:37 GMT   obsolete RFC 850 format
///     Sun Nov  6 08:49:37 1994         obsolete asctime() format
///
/// Names are case-sensitive, as the grammar specifies. The day of the week
/// must be a valid name but isn't checked against the date. A two-digit
/// year more than 50 years in the future is taken to be in the past
/// century, as RFC 9110 requires. Leap seconds (":60") are refused: POSIX
/// time has none, so no server sends one.
///
/// Returns nullopt for anything else, including impossible dates such as
/// 31 Feb. Surrounding spaces and tabs are ignored.
[[nodiscard]] std::optional<std::chrono::sys_seconds> parse_http_date(std::string_view text);

} // namespace http
