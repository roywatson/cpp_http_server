#include "http/url.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using http::parse_query;
using http::percent_decode;
using http::percent_encode_path;
using http::QueryParam;
using http::UrlComponent;

TEST_CASE("percent_decode decodes escapes in either case", "[url]") {
    CHECK(percent_decode("/a%20b", UrlComponent::Path) == "/a b");
    CHECK(percent_decode("%2f%2F", UrlComponent::Path) == "//");
    CHECK(percent_decode("%e2%82%ac", UrlComponent::Path) == "\xE2\x82\xAC"); // UTF-8 euro sign
    CHECK(percent_decode("", UrlComponent::Path) == "");
}

TEST_CASE("percent_decode treats '+' according to the URL component", "[url]") {
    CHECK(percent_decode("a+b", UrlComponent::Path) == "a+b");
    CHECK(percent_decode("a+b", UrlComponent::Query) == "a b");
    CHECK(percent_decode("a%2Bb", UrlComponent::Query) == "a+b");
}

TEST_CASE("percent_decode rejects malformed escapes", "[url]") {
    CHECK_FALSE(percent_decode("%", UrlComponent::Path));
    CHECK_FALSE(percent_decode("%4", UrlComponent::Path));
    CHECK_FALSE(percent_decode("abc%", UrlComponent::Path));
    CHECK_FALSE(percent_decode("%zz", UrlComponent::Path));
    CHECK_FALSE(percent_decode("%4g", UrlComponent::Path));
}

TEST_CASE("parse_query splits and decodes parameters in order", "[url]") {
    const auto params = parse_query("q=hello+world&lang=en&tag=a%26b");

    CHECK(params == std::vector<QueryParam>{
                        {.name = "q", .value = "hello world"},
                        {.name = "lang", .value = "en"},
                        {.name = "tag", .value = "a&b"},
                    });
}

TEST_CASE("parse_query handles edge cases", "[url]") {
    SECTION("empty query") {
        CHECK(parse_query("") == std::vector<QueryParam>{});
    }
    SECTION("parameter without '='") {
        CHECK(parse_query("flag") == std::vector<QueryParam>{{.name = "flag", .value = ""}});
    }
    SECTION("empty pieces are skipped") {
        CHECK(parse_query("&a=1&&b=2&") ==
              std::vector<QueryParam>{{.name = "a", .value = "1"}, {.name = "b", .value = "2"}});
    }
    SECTION("only the first '=' splits") {
        CHECK(parse_query("x=a=b") == std::vector<QueryParam>{{.name = "x", .value = "a=b"}});
    }
    SECTION("duplicates are kept") {
        CHECK(parse_query("a=1&a=2") ==
              std::vector<QueryParam>{{.name = "a", .value = "1"}, {.name = "a", .value = "2"}});
    }
    SECTION("invalid escapes fail the whole query") {
        CHECK_FALSE(parse_query("a=1&b=%zz"));
    }
}

TEST_CASE("percent_encode_path escapes everything but unreserved characters and '/'", "[url]") {
    CHECK(percent_encode_path("/docs/") == "/docs/");
    CHECK(percent_encode_path("/a b/c?d#e") == "/a%20b/c%3Fd%23e");
    CHECK(percent_encode_path("/caf\xC3\xA9") == "/caf%C3%A9");
    CHECK(percent_encode_path("-._~") == "-._~");
}
