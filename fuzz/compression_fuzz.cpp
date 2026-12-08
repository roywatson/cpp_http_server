// Fuzzes gzip compression and Accept-Encoding.
//
// The input is split into pieces: each starts with a length byte, then that
// many bytes (fewer at the end). The first byte also picks the level.
//
// - The pieces go through GzipEncoder as a streamed body does, each with a
//   sync flush, and zlib's own decoder (not the server's code) must give
//   back exactly the input: in full at the end, and after each of the first
//   pieces, everything up to it, since each flush must be decodable at once.
// - gzip() on the whole input must round-trip the same way.
// - accepts_encoding() on the input as an Accept-Encoding value must not
//   depend on the order of its elements.

#include "check.hpp"
#include "gzip.hpp"

#include "http/middleware.hpp"
#include "http/request.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using http::fuzz::check;

/// Inflates gzip data with zlib. With `whole`, it must be one complete
/// member; otherwise a prefix is fine. Nullopt if invalid.
std::optional<std::string> inflate_gzip(std::string_view data, bool whole) {
    z_stream stream{};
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
    for (;;) {
        stream.next_out = buffer.data();
        stream.avail_out = static_cast<uInt>(buffer.size());
        result = inflate(&stream, Z_SYNC_FLUSH);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): bytes to chars
        out.append(reinterpret_cast<const char*>(buffer.data()), buffer.size() - stream.avail_out);
        if (result != Z_OK || stream.avail_out != 0) {
            break; // An error, the end, or all the output there is for now.
        }
    }
    inflateEnd(&stream);
    const bool ok = whole ? (result == Z_STREAM_END && stream.avail_in == 0)
                          : (result == Z_OK || result == Z_BUF_ERROR) && stream.avail_in == 0;
    return ok ? std::optional{out} : std::nullopt;
}

std::vector<std::string_view> split_pieces(std::string_view input) {
    std::vector<std::string_view> pieces;
    while (!input.empty()) {
        const auto length = std::min<std::size_t>(static_cast<unsigned char>(input.front()),
                                                  input.size() - 1);
        pieces.push_back(input.substr(1, length));
        input.remove_prefix(1 + length);
    }
    return pieces;
}

void check_streamed(const std::vector<std::string_view>& pieces, int level) {
    constexpr std::size_t checked_prefixes = 8; // Each re-inflates everything so far.
    http::detail::GzipEncoder encoder{level};
    std::string compressed;
    std::string original;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        compressed += encoder.compress(pieces[i], true);
        original += pieces[i];
        if (i < checked_prefixes) {
            check(inflate_gzip(compressed, false) == original, "each flushed piece decodes at once");
        }
    }
    compressed += encoder.finish();
    check(inflate_gzip(compressed, true) == original, "a streamed body round-trips");
}

bool accepts(std::string value) {
    http::Request request;
    request.headers.add("Accept-Encoding", std::move(value));
    return http::accepts_encoding(request, "gzip");
}

void check_order_independent(std::string_view value) {
    std::vector<std::string_view> elements;
    for (std::size_t start = 0;;) {
        const std::size_t comma = value.find(',', start);
        elements.push_back(value.substr(start, comma - start));
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    std::ranges::reverse(elements);
    std::string reversed{elements.front()};
    for (const std::string_view element : std::span{elements}.subspan(1)) {
        reversed += ',';
        reversed += element;
    }
    check(accepts(std::string{value}) == accepts(reversed),
          "Accept-Encoding doesn't depend on element order");
}

} // namespace

// NOLINTNEXTLINE(readability-identifier-naming): libFuzzer's entry point
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): libFuzzer's interface
    const std::string_view input{reinterpret_cast<const char*>(data), size};
    const int level = input.empty() ? 6 : 1 + (static_cast<unsigned char>(input.front()) % 9);

    const std::vector<std::string_view> pieces = split_pieces(input);
    check_streamed(pieces, level);
    check(inflate_gzip(http::detail::gzip(input, level), true) == input, "gzip() round-trips");
    check_order_independent(input);
    return 0;
}
