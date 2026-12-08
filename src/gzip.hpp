#pragma once

// Private to the library: gzip compression (RFC 1952) through zlib.

#include <memory>
#include <string>
#include <string_view>

namespace http::detail {

/// Compresses a stream of bytes into one gzip member, a piece at a time.
/// Owns a zlib deflate stream (about 256 KiB of state). Not copyable.
class GzipEncoder {
public:
    /// `level` is zlib's compression level, 1 (fastest) to 9 (smallest).
    /// Throws std::invalid_argument for other levels, std::bad_alloc or
    /// std::runtime_error if zlib can't start.
    explicit GzipEncoder(int level);
    ~GzipEncoder();

    GzipEncoder(const GzipEncoder&) = delete;
    GzipEncoder& operator=(const GzipEncoder&) = delete;
    GzipEncoder(GzipEncoder&&) = delete;
    GzipEncoder& operator=(GzipEncoder&&) = delete;

    /// Compresses `data` and returns the output it produced. With `flush`,
    /// all of `data` is in the output (a sync flush), so the receiver can
    /// decompress it at once; without, zlib may hold some back to compress
    /// better.
    [[nodiscard]] std::string compress(std::string_view data, bool flush);

    /// Ends the member: the remaining output and the gzip trailer. Call
    /// once, last.
    [[nodiscard]] std::string finish();

private:
    struct State;
    std::unique_ptr<State> state_;
};

/// `data` gzipped in one go.
[[nodiscard]] std::string gzip(std::string_view data, int level);

} // namespace http::detail
