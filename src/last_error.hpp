#pragma once

// Private helper shared by the library's sources; not part of the public API.

#include <cerrno>
#include <system_error>

namespace http::detail {

/// The current `errno` as a std::error_code in the system category.
[[nodiscard]] inline std::error_code last_error() noexcept {
    return {errno, std::system_category()};
}

} // namespace http::detail
