#include "gzip.hpp"

#include <array>
#include <cstddef>
#include <format>
#include <stdexcept>
#include <zlib.h>

namespace http::detail {

namespace {

/// windowBits for deflateInit2: 15 (a 32 KiB window, the largest), plus 16
/// to ask for a gzip header and trailer instead of zlib's.
constexpr int gzip_window_bits = 15 + 16;
/// zlib's default memory level: about 128 KiB of the state.
constexpr int memory_level = 8;

} // namespace

struct GzipEncoder::State {
    z_stream stream{};
    bool finished = false;
};

GzipEncoder::GzipEncoder(int level)
    : state_{std::make_unique<State>()} {
    if (level < 1 || level > 9) {
        throw std::invalid_argument(std::format("gzip level {} is not 1-9", level));
    }
    const int result = deflateInit2(&state_->stream, level, Z_DEFLATED, gzip_window_bits,
                                    memory_level, Z_DEFAULT_STRATEGY);
    if (result == Z_MEM_ERROR) {
        throw std::bad_alloc{};
    }
    if (result != Z_OK) {
        throw std::runtime_error(std::format("deflateInit2 failed: {}", result));
    }
}

GzipEncoder::~GzipEncoder() {
    deflateEnd(&state_->stream);
}

namespace {

/// Runs deflate over `input` with `flush` until zlib has nothing more to
/// give for it, appending the output to `out`.
void deflate_all(z_stream& stream, std::string_view input, int flush, std::string& out) {
    std::array<unsigned char, 16384> buffer{};
    // zlib's interface isn't const-correct; it never writes to next_in.
    // NOLINTBEGIN(cppcoreguidelines-pro-type-const-cast)
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
    stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(input.data()));
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    // NOLINTEND(cppcoreguidelines-pro-type-const-cast)
    stream.avail_in = static_cast<uInt>(input.size());
    for (;;) {
        stream.next_out = buffer.data();
        stream.avail_out = static_cast<uInt>(buffer.size());
        const int result = deflate(&stream, flush);
        if (result == Z_STREAM_ERROR) {
            throw std::runtime_error("deflate failed");
        }
        const std::size_t produced = buffer.size() - stream.avail_out;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes to chars
        out.append(reinterpret_cast<const char*>(buffer.data()), produced);
        // A full output buffer means zlib may have more; otherwise it has
        // consumed the input and done the flush asked for.
        if (stream.avail_out != 0 || result == Z_STREAM_END) {
            return;
        }
    }
}

} // namespace

std::string GzipEncoder::compress(std::string_view data, bool flush) {
    if (state_->finished) {
        throw std::logic_error("GzipEncoder::compress after finish");
    }
    std::string out;
    // avail_in is 32 bits; feed larger inputs in slices.
    constexpr std::size_t max_slice = std::size_t{1} << 30U;
    while (data.size() > max_slice) {
        deflate_all(state_->stream, data.substr(0, max_slice), Z_NO_FLUSH, out);
        data.remove_prefix(max_slice);
    }
    deflate_all(state_->stream, data, flush ? Z_SYNC_FLUSH : Z_NO_FLUSH, out);
    return out;
}

std::string GzipEncoder::finish() {
    if (state_->finished) {
        throw std::logic_error("GzipEncoder::finish called twice");
    }
    state_->finished = true;
    std::string out;
    deflate_all(state_->stream, {}, Z_FINISH, out);
    return out;
}

std::string gzip(std::string_view data, int level) {
    GzipEncoder encoder{level};
    std::string out = encoder.compress(data, false);
    out += encoder.finish();
    return out;
}

} // namespace http::detail
