#pragma once

#include "http/request.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace http {

/// An entity tag (RFC 9110, section 8.8.3): an opaque string identifying one
/// version of a representation, as sent in the ETag header.
///
/// A strong tag changes whenever the bytes change. A weak tag ("W/" prefix)
/// may stay the same across changes the server considers insignificant.
struct EntityTag {
    /// The tag without its quotes. Must consist of the characters RFC 9110
    /// allows (visible ASCII except '"', and bytes 0x80 and up).
    std::string opaque;
    bool weak = false;

    /// The tag as it appears in a header: "xyz" or W/"xyz".
    [[nodiscard]] std::string to_string() const;

    /// Parses one entity tag, e.g. from an ETag header. Returns nullopt if
    /// `text` isn't exactly one well-formed tag (surrounding spaces aside).
    [[nodiscard]] static std::optional<EntityTag> parse(std::string_view text);

    friend bool operator==(const EntityTag&, const EntityTag&) = default;
};

/// Strong comparison: both tags are strong and their opaque parts are equal.
/// Used for If-Match.
[[nodiscard]] bool strong_match(const EntityTag& a, const EntityTag& b) noexcept;

/// Weak comparison: the opaque parts are equal, weak or not. Used for
/// If-None-Match.
[[nodiscard]] bool weak_match(const EntityTag& a, const EntityTag& b) noexcept;

/// What a handler knows about the current version of the resource it is
/// about to serve, for evaluating conditional requests.
struct Validators {
    std::optional<EntityTag> etag;
    /// Whole seconds, as HTTP dates have no finer precision.
    std::optional<std::chrono::sys_seconds> last_modified;
};

/// The outcome of evaluate_preconditions().
enum class Precondition {
    /// Handle the request normally.
    Proceed,
    /// Answer 304 Not Modified (GET and HEAD only): the client's cached copy
    /// is current.
    NotModified,
    /// Answer 412 Precondition Failed.
    Failed,
};

/// Evaluates the request's If-Match, If-Unmodified-Since, If-None-Match and
/// If-Modified-Since headers against `current`, in the order and with the
/// precedence RFC 9110 (section 13.2.2) prescribes:
///
/// 1. If-Match, if present, must match the current tag (strong comparison;
///    "*" matches anything). Otherwise 412.
/// 2. If there is no If-Match: If-Unmodified-Since, if present and a valid
///    date, must be no earlier than Last-Modified. Otherwise 412.
/// 3. If-None-Match, if present, must match none of the listed tags (weak
///    comparison; "*" matches anything). Otherwise 304 for GET and HEAD,
///    412 for other methods.
/// 4. If there is no If-None-Match, for GET and HEAD only: If-Modified-Since,
///    if present and a valid date not in the future, must be earlier than
///    Last-Modified. Otherwise 304.
///
/// Call it only when the resource exists and the response would otherwise
/// be a success (2xx), as RFC 9110 requires.
///
/// When something can't be evaluated, the answer errs on the safe side: a
/// malformed tag list matches nothing, and If-Unmodified-Since fails when
/// there is no Last-Modified date. So a garbled header never turns a full
/// response into a 304, and never lets a precondition pass by accident.
/// Date headers that aren't valid, or that appear more than once, are
/// ignored, as RFC 9110 requires.
[[nodiscard]] Precondition evaluate_preconditions(const Request& request,
                                                  const Validators& current);

} // namespace http
