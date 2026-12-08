#pragma once

#include "http/request.hpp"
#include "http/response.hpp"

#include <concepts>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace http {

/// Values captured from `{name}` segments of a route pattern.
class PathParams {
public:
    void add(std::string name, std::string value);

    /// The value captured for `name`, if the route has such a parameter.
    [[nodiscard]] std::optional<std::string_view> get(std::string_view name) const noexcept;

    [[nodiscard]] std::size_t size() const noexcept { return params_.size(); }

private:
    std::vector<std::pair<std::string, std::string>> params_;
};

/// A handler that needs the captured path parameters.
template <typename F>
concept RouteHandler =
    std::invocable<const F&, const Request&, const PathParams&> &&
    std::convertible_to<std::invoke_result_t<const F&, const Request&, const PathParams&>,
                        Response>;

/// A handler that only needs the request.
template <typename F>
concept RequestHandler =
    std::invocable<const F&, const Request&> &&
    std::convertible_to<std::invoke_result_t<const F&, const Request&>, Response>;

/// Either kind of handler; Router::add accepts both.
template <typename F>
concept AnyRouteHandler = RouteHandler<F> || RequestHandler<F>;

class Router;

/// The rest of the chain, as seen by a middleware: the middleware added
/// after it, then routing and the route's handler. Calling it returns their
/// response, never throws, and may be done more than once (or not at all,
/// to answer without routing). Cheap to copy; valid only during the call
/// that received it.
class Next {
public:
    Response operator()(const Request& request) const noexcept;

private:
    friend class Router;

    Next(const Router& router, std::size_t index) noexcept
        : router_{&router}
        , index_{index} {}

    const Router* router_;
    std::size_t index_;
};

/// A layer around every request: receives the request and the rest of the
/// chain, and returns a response, usually by calling `next` and adjusting
/// its result.
template <typename F>
concept Middleware =
    std::invocable<const F&, const Request&, Next> &&
    std::convertible_to<std::invoke_result_t<const F&, const Request&, Next>, Response>;

/// Dispatches requests to handlers by method and path.
///
/// Patterns are matched segment by segment against the decoded request path:
///
///     /users              literal segments must match exactly
///     /users/{id}         {name} captures one non-empty segment
///     /static/{path...}   {name...} captures the rest of the path (possibly
///                         empty); it must be the last segment
///
/// Matching is strict about trailing slashes: "/users/" doesn't match
/// "/users". Percent-decoded slashes (%2F) count as separators, because
/// patterns are matched against the decoded path.
///
/// When several patterns match, the most specific wins: literal segments beat
/// parameters, and parameters beat a catch-all, compared from left to right.
/// So "/users/me" is chosen over "/users/{id}" regardless of the order they
/// were added in.
///
/// handle() turns routing failures into responses: 404 when no pattern
/// matches the path, and 405 (with an Allow header) when patterns match but
/// none for the request's method. HEAD requests use the GET route when there
/// is no HEAD route. An exception from a handler becomes a 500.
///
/// Middleware added with use() wraps all of this, for every request,
/// including those that end in 404 or 405:
///
///     router.use(http::server_timing());   // outermost: runs first
///     router.use(http::cors({.allowed_origins = {"https://example.com"}}));
///     router.get("/api/items", list_items);
///
/// The first middleware added is the outermost layer: it sees the request
/// first and the response last. An exception from a middleware or handler
/// becomes a 500 at that layer, so the layers outside it still get a
/// response to work with.
///
/// Handlers and middleware are called concurrently from the server's
/// threads, so they must be safe to call that way.
class Router {
public:
    using Handler = std::function<Response(const Request&, const PathParams&)>;
    using MiddlewareFunction = std::function<Response(const Request&, Next)>;

    /// Adds a middleware inside those already added.
    template <Middleware F>
    void use(F middleware) {
        middleware_.emplace_back(std::move(middleware));
    }

    /// Registers a handler. Throws std::invalid_argument if the pattern is
    /// malformed or the same method and pattern are already registered.
    template <AnyRouteHandler F>
    void add(Method method, std::string_view pattern, F handler) {
        if constexpr (RouteHandler<F>) {
            add_route(method, pattern, Handler{std::move(handler)});
        } else {
            add_route(method, pattern,
                      Handler{[h = std::move(handler)](const Request& request, const PathParams&) {
                          return h(request);
                      }});
        }
    }

    template <AnyRouteHandler F>
    void get(std::string_view pattern, F handler) {
        add(Method::Get, pattern, std::move(handler));
    }

    template <AnyRouteHandler F>
    void post(std::string_view pattern, F handler) {
        add(Method::Post, pattern, std::move(handler));
    }

    template <AnyRouteHandler F>
    void put(std::string_view pattern, F handler) {
        add(Method::Put, pattern, std::move(handler));
    }

    template <AnyRouteHandler F>
    void patch(std::string_view pattern, F handler) {
        add(Method::Patch, pattern, std::move(handler));
    }

    /// Routes `request` and returns the handler's response, or an error
    /// response as described above. Never throws.
    [[nodiscard]] Response handle(const Request& request) const noexcept;

private:
    struct Segment {
        enum class Kind { Literal, Param, CatchAll };

        Kind kind;
        std::string text; ///< The literal text, or the parameter name.
    };

    struct Route {
        Method method;
        std::string pattern;
        std::vector<Segment> segments;
        Handler handler;
    };

    void add_route(Method method, std::string_view pattern, Handler handler);

    [[nodiscard]] static bool match(const Route& route, const std::vector<std::string_view>& path,
                                    PathParams& params);

    [[nodiscard]] static bool more_specific(const Route& a, const Route& b) noexcept;

    [[nodiscard]] const Route* find_best(Method method, const std::vector<std::string_view>& path,
                                         PathParams& params) const;

    [[nodiscard]] Response dispatch(const Request& request) const;

    /// Runs the chain from middleware `index` inwards; past the last
    /// middleware, dispatches. Turns an exception into a 500.
    [[nodiscard]] Response run(std::size_t index, const Request& request) const noexcept;

    friend class Next;

    std::vector<Route> routes_;
    std::vector<MiddlewareFunction> middleware_;
};

} // namespace http
