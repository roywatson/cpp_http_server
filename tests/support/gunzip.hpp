#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace http::test {

/// Decompresses gzip data with zlib, independently of the server's encoder.
/// With `require_end`, the data must be one complete gzip member, trailer
/// (CRC and length) included; without, a prefix of one is enough, and what
/// it holds so far is returned. Nullopt if the data isn't valid gzip.
[[nodiscard]] std::optional<std::string> gunzip(std::string_view data, bool require_end = true);

} // namespace http::test
