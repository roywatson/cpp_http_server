#pragma once

// A check that stays on in every build type, for the invariants the fuzz
// targets verify. A failed check aborts, which libFuzzer reports as a crash
// and saves the input that caused it.

#include <cstdlib>
#include <iostream>
#include <source_location>

namespace http::fuzz {

inline void check(bool condition, const char* what,
                  std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed: " << what
                  << std::endl; // Flushed: abort() won't.
        std::abort();
    }
}

} // namespace http::fuzz
