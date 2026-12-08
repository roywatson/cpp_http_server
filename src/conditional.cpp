#include "http/conditional.hpp"

#include "ascii.hpp"
#include "http/http_date.hpp"

#include <algorithm>
#include <vector>

namespace http {

namespace chrono = std::chrono;

namespace {

/// RFC 9110 `etagc`: '!', '#' to '~', and obs-text (0x80 and up).
[[nodiscard]] constexpr bool is_etagc(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return u == 0x21 || (u >= 0x23 && u != 0x7F);
}

/// Removes leading spaces and tabs.
[[nodiscard]] std::string_view skip_ows(std::string_view text) noexcept {
    text.remove_prefix(std::min(text.find_first_not_of(" \t"), text.size()));
    return text;
}

/// Parses an entity tag at the start of `text` and removes it from `text`.
[[nodiscard]] std::optional<EntityTag> take_tag(std::string_view& text) {
    EntityTag tag;
    if (text.starts_with("W/")) {
        tag.weak = true;
        text.remove_prefix(2);
    }
    if (!text.starts_with('"')) {
        return std::nullopt;
    }
    text.remove_prefix(1);
    const auto end = text.find('"');
    if (end == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view opaque = text.substr(0, end);
    if (!std::ranges::all_of(opaque, is_etagc)) {
        return std::nullopt;
    }
    tag.opaque = opaque;
    text.remove_prefix(end + 1);
    return tag;
}

/// The value of If-Match or If-None-Match: "*", or a list of tags.
struct TagList {
    bool any = false;
    std::vector<EntityTag> tags;
};

/// Parses `"*" / 1#entity-tag`. Empty list elements are allowed, as for
/// every HTTP list. Returns nullopt if the value is malformed.
[[nodiscard]] std::optional<TagList> parse_tag_list(std::string_view text) {
    if (detail::trim_ows(text) == "*") {
        return TagList{.any = true, .tags = {}};
    }
    TagList list;
    for (;;) {
        text.remove_prefix(std::min(text.find_first_not_of(" \t,"), text.size()));
        if (text.empty()) {
            break;
        }
        auto tag = take_tag(text);
        if (!tag) {
            return std::nullopt;
        }
        list.tags.push_back(std::move(*tag));
        text = skip_ows(text);
        if (!text.empty() && text.front() != ',') {
            return std::nullopt;
        }
    }
    if (list.tags.empty()) {
        return std::nullopt;
    }
    return list;
}

/// All fields named `name`, combined into one list as RFC 9110 allows.
[[nodiscard]] std::string combined_value(const Headers& headers, std::string_view name) {
    std::string value;
    for (const HeaderField& field : headers) {
        if (detail::iequals(field.name, name)) {
            if (!value.empty()) {
                value += ", ";
            }
            value += field.value;
        }
    }
    return value;
}

/// If-Match: true if the current tag matches one listed, by strong
/// comparison, or the list is "*".
[[nodiscard]] bool if_match(const Request& request, const Validators& current) {
    const auto list = parse_tag_list(combined_value(request.headers, "If-Match"));
    if (!list) {
        return false;
    }
    if (list->any) {
        return true;
    }
    return current.etag && std::ranges::any_of(list->tags, [&](const EntityTag& tag) {
               return strong_match(tag, *current.etag);
           });
}

/// If-None-Match: true if the current tag matches none listed, by weak
/// comparison, and the list isn't "*". A malformed list matches nothing.
[[nodiscard]] bool if_none_match(const Request& request, const Validators& current) {
    const auto list = parse_tag_list(combined_value(request.headers, "If-None-Match"));
    if (!list) {
        return true;
    }
    if (list->any) {
        return false;
    }
    return !current.etag || std::ranges::none_of(list->tags, [&](const EntityTag& tag) {
        return weak_match(tag, *current.etag);
    });
}

/// The date in header `name`, if it appears exactly once and is valid.
[[nodiscard]] std::optional<chrono::sys_seconds> date_header(const Request& request,
                                                             std::string_view name) {
    if (request.headers.count(name) != 1) {
        return std::nullopt;
    }
    return parse_http_date(request.headers.get(name).value_or(""));
}

} // namespace

std::string EntityTag::to_string() const {
    return (weak ? "W/\"" : "\"") + opaque + "\"";
}

std::optional<EntityTag> EntityTag::parse(std::string_view text) {
    text = detail::trim_ows(text);
    auto tag = take_tag(text);
    if (!tag || !text.empty()) {
        return std::nullopt;
    }
    return tag;
}

bool strong_match(const EntityTag& a, const EntityTag& b) noexcept {
    return !a.weak && !b.weak && a.opaque == b.opaque;
}

bool weak_match(const EntityTag& a, const EntityTag& b) noexcept {
    return a.opaque == b.opaque;
}

Precondition evaluate_preconditions(const Request& request, const Validators& current) {
    const bool get_or_head = request.method == Method::Get || request.method == Method::Head;

    if (request.headers.contains("If-Match")) {
        if (!if_match(request, current)) {
            return Precondition::Failed;
        }
    } else if (const auto since = date_header(request, "If-Unmodified-Since")) {
        if (!current.last_modified || *current.last_modified > *since) {
            return Precondition::Failed;
        }
    }

    if (request.headers.contains("If-None-Match")) {
        if (!if_none_match(request, current)) {
            return get_or_head ? Precondition::NotModified : Precondition::Failed;
        }
    } else if (get_or_head) {
        const auto since = date_header(request, "If-Modified-Since");
        // A date in the future can't come from an earlier response, so it
        // says nothing about the client's copy.
        const bool valid = since && *since <= chrono::system_clock::now();
        if (valid && current.last_modified && *current.last_modified <= *since) {
            return Precondition::NotModified;
        }
    }
    return Precondition::Proceed;
}

} // namespace http
