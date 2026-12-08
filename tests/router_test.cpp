#include "http/router.hpp"

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>
#include <string_view>

using http::Method;
using http::PathParams;
using http::Request;
using http::Response;
using http::Router;
using http::Status;

namespace {

Request make_request(Method method, std::string path) {
    Request request;
    request.method = method;
    request.target = path;
    request.path = std::move(path);
    return request;
}

/// A handler that answers with a fixed body, to see which route was chosen.
auto reply(std::string body) {
    return [body = std::move(body)](const Request&) {
        return Response::text(Status::Ok, body);
    };
}

/// The body of the response to `method path`.
std::string body_for(const Router& router, Method method, std::string path) {
    return router.handle(make_request(method, std::move(path))).body;
}

} // namespace

// ---- Handler concepts -------------------------------------------------------

namespace {

struct NotAHandler {};

// C++20 allows lambdas in unevaluated contexts, so handler types can be named
// without defining functions that are never called.
using WithParams = decltype([](const Request&, const PathParams&) { return Response{}; });
using WithoutParams = decltype([](const Request&) { return Response{}; });
using WrongReturn = decltype([](const Request&) { return 42; });

} // namespace

static_assert(http::RouteHandler<WithParams>);
static_assert(http::RequestHandler<WithoutParams>);
static_assert(http::AnyRouteHandler<WithParams> && http::AnyRouteHandler<WithoutParams>);
static_assert(!http::AnyRouteHandler<NotAHandler>);
static_assert(!http::AnyRouteHandler<WrongReturn>);

// ---- Matching ---------------------------------------------------------------

TEST_CASE("Router matches literal paths", "[router]") {
    Router router;
    router.get("/", reply("root"));
    router.get("/about", reply("about"));
    router.get("/docs/intro", reply("intro"));

    CHECK(body_for(router, Method::Get, "/") == "root");
    CHECK(body_for(router, Method::Get, "/about") == "about");
    CHECK(body_for(router, Method::Get, "/docs/intro") == "intro");
}

TEST_CASE("Router captures path parameters", "[router]") {
    Router router;
    router.get("/users/{id}/posts/{post_id}", [](const Request&, const PathParams& params) {
        return Response::text(Status::Ok, std::string{*params.get("id")} + ":" +
                                              std::string{*params.get("post_id")});
    });

    CHECK(body_for(router, Method::Get, "/users/42/posts/7") == "42:7");
}

TEST_CASE("Router captures the rest of the path with a catch-all", "[router]") {
    Router router;
    router.get("/static/{path...}", [](const Request&, const PathParams& params) {
        return Response::text(Status::Ok, "[" + std::string{*params.get("path")} + "]");
    });

    CHECK(body_for(router, Method::Get, "/static/css/site.css") == "[css/site.css]");
    CHECK(body_for(router, Method::Get, "/static/") == "[]");
    CHECK(body_for(router, Method::Get, "/static") == "[]");
}

TEST_CASE("Router is strict about segments", "[router]") {
    Router router;
    router.get("/users", reply("list"));
    router.get("/users/{id}", reply("one"));

    CHECK(router.handle(make_request(Method::Get, "/users/")).status == Status::NotFound);
    CHECK(router.handle(make_request(Method::Get, "/users/1/extra")).status == Status::NotFound);
    CHECK(router.handle(make_request(Method::Get, "/Users")).status == Status::NotFound);
}

TEST_CASE("Router chooses the most specific route regardless of order", "[router]") {
    Router router;
    router.get("/files/{path...}", reply("catch-all"));
    router.get("/users/{id}", reply("param"));
    router.get("/users/me", reply("literal"));
    router.get("/files/{name}", reply("one segment"));

    CHECK(body_for(router, Method::Get, "/users/me") == "literal");
    CHECK(body_for(router, Method::Get, "/users/42") == "param");
    CHECK(body_for(router, Method::Get, "/files/a.txt") == "one segment");
    CHECK(body_for(router, Method::Get, "/files/a/b.txt") == "catch-all");
}

// ---- Errors -----------------------------------------------------------------

TEST_CASE("Router answers 404 when no route matches the path", "[router]") {
    Router router;
    router.get("/exists", reply("ok"));

    const Response response = router.handle(make_request(Method::Get, "/missing"));
    CHECK(response.status == Status::NotFound);
    CHECK(response.body == "404 Not Found\n");
}

TEST_CASE("Router answers 405 with Allow when only the method is wrong", "[router]") {
    Router router;
    router.get("/items/{id}", reply("get"));
    router.put("/items/{id}", reply("put"));
    router.add(Method::Delete, "/items/{id}", reply("delete"));

    const Response response = router.handle(make_request(Method::Post, "/items/1"));
    CHECK(response.status == Status::MethodNotAllowed);
    CHECK(response.headers.get("Allow") == "GET, HEAD, PUT, DELETE");
}

TEST_CASE("Router turns handler exceptions into 500", "[router]") {
    Router router;
    router.get("/boom", [](const Request&) -> Response { throw std::runtime_error("boom"); });

    CHECK(router.handle(make_request(Method::Get, "/boom")).status == Status::InternalServerError);
}

TEST_CASE("Router doesn't route the asterisk-form target", "[router]") {
    Router router;
    router.get("/", reply("root"));

    CHECK(router.handle(make_request(Method::Options, "*")).status == Status::NotFound);
}

// ---- HEAD -------------------------------------------------------------------

TEST_CASE("Router uses the GET route for HEAD when there is no HEAD route", "[router]") {
    Router router;
    router.get("/page", reply("from get"));

    CHECK(body_for(router, Method::Head, "/page") == "from get");

    SECTION("an explicit HEAD route takes precedence") {
        router.add(Method::Head, "/page", reply("from head"));
        CHECK(body_for(router, Method::Head, "/page") == "from head");
    }
}

// ---- Registration -----------------------------------------------------------

TEST_CASE("Router rejects malformed patterns", "[router]") {
    Router router;
    const auto ok = reply("");

    CHECK_THROWS_AS(router.get("no-slash", ok), std::invalid_argument);
    CHECK_THROWS_AS(router.get("/a{b}", ok), std::invalid_argument);
    CHECK_THROWS_AS(router.get("/{unterminated", ok), std::invalid_argument);
    CHECK_THROWS_AS(router.get("/{}", ok), std::invalid_argument);
    CHECK_THROWS_AS(router.get("/{1st}", ok), std::invalid_argument);
    CHECK_THROWS_AS(router.get("/{a-b}", ok), std::invalid_argument);
    CHECK_THROWS_AS(router.get("/{rest...}/more", ok), std::invalid_argument);
    CHECK_THROWS_AS(router.get("/{id}/{id}", ok), std::invalid_argument);
}

TEST_CASE("Router rejects a duplicate method and pattern", "[router]") {
    Router router;
    router.get("/a/{id}", reply(""));

    CHECK_THROWS_AS(router.get("/a/{id}", reply("")), std::invalid_argument);
    CHECK_NOTHROW(router.post("/a/{id}", reply("")));
}
