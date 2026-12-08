#pragma once

// How Catch2 prints this project's types in test output.
//
// Every test file that checks or captures one of these types must include
// this header. Otherwise that file instantiates Catch2's generic StringMaker
// for the type, and the program ends up with two different definitions of
// the same specialization: an ODR violation, in which the linker silently
// keeps one of them.

#include "http/server.hpp"

#include <catch2/catch_tostring.hpp>

#include <string>

template <>
struct Catch::StringMaker<http::IoModel> {
    static std::string convert(http::IoModel io) { return std::string{http::to_string(io)}; }
};
