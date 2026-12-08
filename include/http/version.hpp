#pragma once

#include <string_view>

namespace http {

/// The library version as "MAJOR.MINOR.PATCH", taken from the CMake project version.
[[nodiscard]] std::string_view version() noexcept;

} // namespace http
