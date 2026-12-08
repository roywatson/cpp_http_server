#pragma once

#include <string_view>

namespace http {

/// The Content-Type for a file name or path, chosen by its extension
/// (case-insensitively). Text types include "; charset=utf-8". Unknown or
/// missing extensions get "application/octet-stream", so browsers download
/// rather than guess.
[[nodiscard]] std::string_view mime_type(std::string_view filename) noexcept;

} // namespace http
