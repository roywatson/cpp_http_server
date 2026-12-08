#include "support/gunzip.hpp"

#include <array>
#include <cstddef>
#include <zlib.h>

namespace http::test {

std::optional<std::string> gunzip(std::string_view data, bool require_end) {
    z_stream stream{};
    // 15 + 16: a 32 KiB window, gzip format only (not zlib, not raw).
    if (inflateInit2(&stream, 15 + 16) != Z_OK) {
        return std::nullopt;
    }
    // zlib's interface isn't const-correct; it never writes to next_in.
    // NOLINTBEGIN(cppcoreguidelines-pro-type-const-cast)
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data.data()));
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    // NOLINTEND(cppcoreguidelines-pro-type-const-cast)
    stream.avail_in = static_cast<uInt>(data.size());
    std::string out;
    std::array<unsigned char, 16384> buffer{};
    int result = Z_OK;
    while (result == Z_OK) {
        stream.next_out = buffer.data();
        stream.avail_out = static_cast<uInt>(buffer.size());
        result = inflate(&stream, Z_SYNC_FLUSH);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes to chars
        out.append(reinterpret_cast<const char*>(buffer.data()), buffer.size() - stream.avail_out);
        if (result == Z_OK && stream.avail_in == 0 && stream.avail_out != 0) {
            break; // All input used; the member may not be finished.
        }
    }
    inflateEnd(&stream);
    const bool ended = result == Z_STREAM_END && stream.avail_in == 0;
    const bool partial_ok = !require_end && (result == Z_OK || result == Z_BUF_ERROR);
    if (!ended && !partial_ok) {
        return std::nullopt;
    }
    return out;
}

} // namespace http::test
