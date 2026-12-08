#include "http/mime.hpp"

#include "ascii.hpp"

#include <array>
#include <utility>

namespace http {

namespace {

constexpr std::string_view default_type = "application/octet-stream";

constexpr std::array<std::pair<std::string_view, std::string_view>, 31> types{{
    // Text
    {"html", "text/html; charset=utf-8"},
    {"htm", "text/html; charset=utf-8"},
    {"css", "text/css; charset=utf-8"},
    {"js", "text/javascript; charset=utf-8"},
    {"mjs", "text/javascript; charset=utf-8"},
    {"txt", "text/plain; charset=utf-8"},
    {"md", "text/markdown; charset=utf-8"},
    {"csv", "text/csv; charset=utf-8"},
    {"xml", "application/xml"},
    {"json", "application/json"},
    {"map", "application/json"},
    {"wasm", "application/wasm"},
    {"pdf", "application/pdf"},
    {"zip", "application/zip"},
    {"gz", "application/gzip"},
    // Images
    {"png", "image/png"},
    {"jpg", "image/jpeg"},
    {"jpeg", "image/jpeg"},
    {"gif", "image/gif"},
    {"webp", "image/webp"},
    {"avif", "image/avif"},
    {"svg", "image/svg+xml"},
    {"ico", "image/x-icon"},
    // Fonts
    {"woff", "font/woff"},
    {"woff2", "font/woff2"},
    {"ttf", "font/ttf"},
    {"otf", "font/otf"},
    // Audio and video
    {"mp3", "audio/mpeg"},
    {"wav", "audio/wav"},
    {"mp4", "video/mp4"},
    {"webm", "video/webm"},
}};

} // namespace

std::string_view mime_type(std::string_view filename) noexcept {
    // Only the last path segment counts: "dir.v2/file" has no extension.
    const auto slash = filename.rfind('/');
    if (slash != std::string_view::npos) {
        filename.remove_prefix(slash + 1);
    }
    const auto dot = filename.rfind('.');
    // A leading dot marks a hidden file (".profile"), not an extension.
    if (dot == std::string_view::npos || dot == 0) {
        return default_type;
    }
    filename.remove_prefix(dot + 1);

    for (const auto& [extension, type] : types) {
        if (detail::iequals(extension, filename)) {
            return type;
        }
    }
    return default_type;
}

} // namespace http
