#include "http/url.hpp"

#include "ascii.hpp"

#include <utility>

namespace http {

namespace {

/// The value of a hex digit, or -1 if `c` isn't one.
[[nodiscard]] constexpr int hex_value(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

} // namespace

std::optional<std::string> percent_decode(std::string_view input, UrlComponent component) {
    std::string out;
    out.reserve(input.size());

    while (!input.empty()) {
        const char c = input.front();
        if (c == '%') {
            if (input.size() < 3) {
                return std::nullopt;
            }
            const int high = hex_value(input[1]);
            const int low = hex_value(input[2]);
            if (high < 0 || low < 0) {
                return std::nullopt;
            }
            out.push_back(static_cast<char>((high * 16) + low));
            input.remove_prefix(3);
            continue;
        }
        out.push_back(c == '+' && component == UrlComponent::Query ? ' ' : c);
        input.remove_prefix(1);
    }
    return out;
}

std::string percent_encode_path(std::string_view path) {
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(path.size());
    for (const char c : path) {
        const bool keep = detail::is_alpha(c) || detail::is_digit(c) || c == '-' || c == '.' ||
                          c == '_' || c == '~' || c == '/';
        if (keep) {
            out.push_back(c);
        } else {
            const auto byte = static_cast<unsigned char>(c);
            out.push_back('%');
            out.push_back(hex[byte >> 4U]);
            out.push_back(hex[byte & 0x0FU]);
        }
    }
    return out;
}

std::optional<std::vector<QueryParam>> parse_query(std::string_view query) {
    std::vector<QueryParam> params;

    while (!query.empty()) {
        const auto [piece, rest] = detail::split_once(query, '&');
        query = rest;
        if (piece.empty()) {
            continue;
        }

        const auto [raw_name, raw_value] = detail::split_once(piece, '=');
        auto name = percent_decode(raw_name, UrlComponent::Query);
        auto value = percent_decode(raw_value, UrlComponent::Query);
        if (!name || !value) {
            return std::nullopt;
        }
        params.push_back({.name = std::move(*name), .value = std::move(*value)});
    }
    return params;
}

} // namespace http
