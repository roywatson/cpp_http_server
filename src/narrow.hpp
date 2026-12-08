#pragma once

// Private to the library.

#include <cassert>
#include <concepts>
#include <utility>

namespace http::detail {

/// Converts between integer types whose sizes differ by platform, such as
/// nfds_t or suseconds_t, asserting that the value fits.
///
/// A plain static_cast is flagged on one platform or the other: GCC's
/// -Wuseless-cast where the two types are the same, -Wconversion where the
/// target is narrower and the cast is left out. A cast between dependent
/// types in a template is flagged on neither.
template <std::integral To, std::integral From>
[[nodiscard]] constexpr To narrow(From value) noexcept {
    assert(std::in_range<To>(value));
    return static_cast<To>(value);
}

} // namespace http::detail
