#include "http/router.hpp"

#include "ascii.hpp"

#include <algorithm>
#include <array>
#include <exception>
#include <stdexcept>

namespace http {

using detail::is_alpha;
using detail::is_digit;

namespace {

/// Splits a path into its segments: "/a/b" -> {"a", "b"}, "/" -> {""},
/// "/a/" -> {"a", ""}. The path must start with '/'.
[[nodiscard]] std::vector<std::string_view> split_path(std::string_view path) {
    std::vector<std::string_view> segments;
    path.remove_prefix(1);
    for (;;) {
        const auto slash = path.find('/');
        segments.push_back(path.substr(0, slash));
        if (slash == std::string_view::npos) {
            return segments;
        }
        path.remove_prefix(slash + 1);
    }
}

[[nodiscard]] bool is_param_name(std::string_view name) noexcept {
    return !name.empty() && !is_digit(name.front()) &&
           std::ranges::all_of(name, [](char c) { return is_alpha(c) || is_digit(c) || c == '_'; });
}

[[noreturn]] void invalid_pattern(std::string_view pattern, std::string_view reason) {
    throw std::invalid_argument("invalid route pattern \"" + std::string{pattern} +
                                "\": " + std::string{reason});
}

/// Joins `segments` from `first` onwards with '/'.
[[nodiscard]] std::string join_from(const std::vector<std::string_view>& segments,
                                    std::size_t first) {
    std::string joined;
    for (std::size_t i = first; i < segments.size(); ++i) {
        if (i > first) {
            joined += '/';
        }
        joined += segments[i];
    }
    return joined;
}

constexpr std::array all_methods{Method::Get,    Method::Head,  Method::Post,   Method::Put,
                                 Method::Delete, Method::Patch, Method::Options};

} // namespace

// ---- PathParams -------------------------------------------------------------

void PathParams::add(std::string name, std::string value) {
    params_.emplace_back(std::move(name), std::move(value));
}

std::optional<std::string_view> PathParams::get(std::string_view name) const noexcept {
    for (const auto& [param_name, value] : params_) {
        if (param_name == name) {
            return value;
        }
    }
    return std::nullopt;
}

// ---- Registration -----------------------------------------------------------

void Router::add_route(Method method, std::string_view pattern, Handler handler) {
    if (!pattern.starts_with('/')) {
        invalid_pattern(pattern, "must start with '/'");
    }

    Route route{.method = method,
                .pattern = std::string{pattern},
                .segments = {},
                .handler = std::move(handler)};

    const auto parts = split_path(pattern);
    for (std::size_t i = 0; i < parts.size(); ++i) {
        std::string_view part = parts[i];
        if (!part.starts_with('{')) {
            if (part.find_first_of("{}") != std::string_view::npos) {
                invalid_pattern(pattern, "braces must enclose a whole segment");
            }
            route.segments.push_back({.kind = Segment::Kind::Literal, .text = std::string{part}});
            continue;
        }

        if (!part.ends_with('}')) {
            invalid_pattern(pattern, "unterminated '{'");
        }
        part = part.substr(1, part.size() - 2);

        auto kind = Segment::Kind::Param;
        if (part.ends_with("...")) {
            if (i + 1 != parts.size()) {
                invalid_pattern(pattern, "a {name...} catch-all must be the last segment");
            }
            part.remove_suffix(3);
            kind = Segment::Kind::CatchAll;
        }
        if (!is_param_name(part)) {
            invalid_pattern(pattern, "parameter names must be identifiers");
        }
        const bool duplicate = std::ranges::any_of(route.segments, [part](const Segment& s) {
            return s.kind != Segment::Kind::Literal && s.text == part;
        });
        if (duplicate) {
            invalid_pattern(pattern, "duplicate parameter name");
        }
        route.segments.push_back({.kind = kind, .text = std::string{part}});
    }

    const bool already_registered = std::ranges::any_of(routes_, [&](const Route& existing) {
        return existing.method == method && existing.pattern == route.pattern;
    });
    if (already_registered) {
        invalid_pattern(pattern, "already registered for " + std::string{to_string(method)});
    }

    routes_.push_back(std::move(route));
}

// ---- Matching ---------------------------------------------------------------

bool Router::match(const Route& route, const std::vector<std::string_view>& path,
                   PathParams& params) {
    for (std::size_t i = 0; i < route.segments.size(); ++i) {
        const Segment& segment = route.segments[i];
        if (segment.kind == Segment::Kind::CatchAll) {
            params.add(segment.text, join_from(path, i));
            return true;
        }
        if (i >= path.size()) {
            return false;
        }
        if (segment.kind == Segment::Kind::Literal) {
            if (path[i] != segment.text) {
                return false;
            }
        } else {
            if (path[i].empty()) {
                return false;
            }
            params.add(segment.text, std::string{path[i]});
        }
    }
    return route.segments.size() == path.size();
}

// Compares segment kinds from left to right: Literal < Param < CatchAll.
bool Router::more_specific(const Route& a, const Route& b) noexcept {
    return std::ranges::lexicographical_compare(a.segments, b.segments, {}, &Segment::kind,
                                                &Segment::kind);
}

const Router::Route* Router::find_best(Method method, const std::vector<std::string_view>& path,
                                       PathParams& params) const {
    const Route* best = nullptr;
    for (const Route& route : routes_) {
        if (route.method != method) {
            continue;
        }
        PathParams candidate_params;
        if (!match(route, path, candidate_params)) {
            continue;
        }
        // Strictly more specific only, so the earliest of equals wins.
        if (best == nullptr || more_specific(route, *best)) {
            best = &route;
            params = std::move(candidate_params);
        }
    }
    return best;
}

// ---- Dispatch ---------------------------------------------------------------

Response Router::dispatch(const Request& request) const {
    if (!request.path.starts_with('/')) {
        return Response::error(Status::NotFound); // e.g. "OPTIONS *".
    }
    const auto path = split_path(request.path);

    PathParams params;
    const Route* route = find_best(request.method, path, params);
    if (route == nullptr && request.method == Method::Head) {
        route = find_best(Method::Get, path, params);
    }
    if (route != nullptr) {
        return route->handler(request, params);
    }

    // No route for this method. If the path matches other methods, it's a 405.
    std::string allow;
    for (const Method method : all_methods) {
        const bool allowed = std::ranges::any_of(routes_, [&](const Route& r) {
            PathParams ignored;
            const bool method_matches =
                r.method == method || (method == Method::Head && r.method == Method::Get);
            return method_matches && match(r, path, ignored);
        });
        if (allowed) {
            allow += allow.empty() ? "" : ", ";
            allow += to_string(method);
        }
    }

    if (allow.empty()) {
        return Response::error(Status::NotFound);
    }
    Response response = Response::error(Status::MethodNotAllowed);
    response.headers.set("Allow", std::move(allow));
    return response;
}

Response Router::run(std::size_t index, const Request& request) const noexcept {
    // A failing handler or middleware, or running out of memory, must not
    // take down the connection without an answer.
    try {
        if (index == middleware_.size()) {
            return dispatch(request);
        }
        return middleware_[index](request, Next{*this, index + 1});
    } catch (...) {
        try {
            return Response::error(Status::InternalServerError);
        } catch (...) {
            // Built without allocating, so it can't throw even after
            // std::bad_alloc.
            return Response{.status = Status::InternalServerError, .headers = {}, .body = {}};
        }
    }
}

Response Router::handle(const Request& request) const noexcept {
    return run(0, request);
}

Response Next::operator()(const Request& request) const noexcept {
    return router_->run(index_, request);
}

} // namespace http
