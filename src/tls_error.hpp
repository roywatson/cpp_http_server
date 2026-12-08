#pragma once

// Private to the library: OpenSSL error reporting.

#include <string>

namespace http::detail {

/// Takes the calling thread's OpenSSL errors off its error queue and
/// describes them, oldest first.
[[nodiscard]] std::string openssl_error_reason();

} // namespace http::detail
