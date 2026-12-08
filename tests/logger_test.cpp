#include "http/logger.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using http::Logger;
using http::LoggerOptions;
using http::LogLevel;

namespace {

struct FileCloser {
    void operator()(std::FILE* file) const noexcept {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): this deleter is where ownership ends
        static_cast<void>(std::fclose(file));
    }
};

using File = std::unique_ptr<std::FILE, FileCloser>;

/// A temporary file to log into, read back after the logger is flushed.
struct Sink {
    File file{std::tmpfile()};

    [[nodiscard]] std::FILE* get() const noexcept { return file.get(); }

    [[nodiscard]] std::string contents() const {
        REQUIRE(std::fseek(file.get(), 0, SEEK_SET) == 0);
        std::string out;
        std::vector<char> chunk(4096);
        while (const std::size_t n = std::fread(chunk.data(), 1, chunk.size(), file.get())) {
            out.append(chunk.data(), n);
        }
        return out;
    }
};

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    for (std::size_t end = text.find('\n'); end != std::string::npos;
         end = text.find('\n', start)) {
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

constexpr LoggerOptions plain{.min_level = LogLevel::Info, .timestamps = false};

} // namespace

TEST_CASE("Logger writes formatted lines with their level", "[logger]") {
    const Sink sink;
    {
        Logger log{sink.get(), plain};
        log.info("hello {}", "world");
        log.warning("{} + {} = {}", 1, 2, 3);
        log.error("bad");
    }
    CHECK(sink.contents() == "INFO  hello world\nWARN  1 + 2 = 3\nERROR bad\n");
}

TEST_CASE("Logger drops lines below its level", "[logger]") {
    const Sink sink;
    {
        Logger log{sink.get(), {.min_level = LogLevel::Warning, .timestamps = false}};
        CHECK_FALSE(log.enabled(LogLevel::Info));
        log.debug("no");
        log.info("no");
        log.warning("yes");
    }
    CHECK(sink.contents() == "WARN  yes\n");
}

TEST_CASE("Logger timestamps lines in UTC", "[logger]") {
    const Sink sink;
    {
        Logger log{sink.get()};
        log.info("stamped");
    }
    // e.g. "2024-01-15T14:39:57.123Z INFO  stamped"
    const std::string line = sink.contents();
    REQUIRE(line.size() > 24);
    CHECK(line[4] == '-');
    CHECK(line[10] == 'T');
    CHECK(line[19] == '.');
    CHECK(line[23] == 'Z');
    CHECK_THAT(line, Catch::Matchers::EndsWith(" INFO  stamped\n"));
}

TEST_CASE("Logger::flush waits until earlier lines are written", "[logger]") {
    const Sink sink;
    Logger log{sink.get(), plain};
    log.info("one");
    log.info("two");
    log.flush();
    CHECK(sink.contents() == "INFO  one\nINFO  two\n");
}

TEST_CASE("Logger keeps lines whole when many threads log at once", "[logger]") {
    constexpr int threads = 8;
    constexpr int per_thread = 500;
    const Sink sink;
    {
        Logger log{sink.get(), plain};
        std::vector<std::jthread> writers;
        writers.reserve(threads);
        for (int t = 0; t < threads; ++t) {
            writers.emplace_back([&log, t] {
                for (int i = 0; i < per_thread; ++i) {
                    log.info("thread {} line {} {}", t, i, std::string(40, 'x'));
                }
            });
        }
    }
    const auto lines = lines_of(sink.contents());
    REQUIRE(lines.size() == std::size_t{threads} * per_thread);
    for (const auto& line : lines) {
        REQUIRE_THAT(line, Catch::Matchers::StartsWith("INFO  thread ") &&
                               Catch::Matchers::EndsWith(std::string(40, 'x')));
    }
}

TEST_CASE("Logger drops lines rather than block when its sink can't keep up", "[logger]") {
    // A pipe nobody reads yet: once its buffer is full, the writer thread
    // blocks in fwrite and the queue fills up.
    std::array<int, 2> fds{};
    REQUIRE(::pipe(fds.data()) == 0);
    File read_end{::fdopen(fds[0], "r")};
    File write_end{::fdopen(fds[1], "w")};
    REQUIRE(read_end);
    REQUIRE(write_end);

    constexpr std::size_t max_pending = 4;
    std::string output;
    std::jthread reader;
    {
        Logger log{write_end.get(), {.max_pending = max_pending, .timestamps = false}};
        log.info("{}", std::string(std::size_t{256} * 1024, 'x')); // Larger than a pipe buffer.
        // At most max_pending lines can wait while the writer is blocked (plus
        // at most max_pending more taken with the big line), so some of these
        // must be dropped, and the calls must still return promptly.
        for (std::size_t i = 0; i < 3 * max_pending; ++i) {
            log.info("small {}", i);
        }
        CHECK(log.dropped() > 0);

        // Now drain the pipe, so the logger can finish when it is destroyed.
        reader = std::jthread{[&] {
            std::vector<char> chunk(65536);
            while (const std::size_t n =
                       std::fread(chunk.data(), 1, chunk.size(), read_end.get())) {
                output.append(chunk.data(), n);
            }
        }};
    }
    write_end.reset(); // The logger has written everything: EOF for the reader.
    reader.join();
    CHECK_THAT(output, Catch::Matchers::ContainsSubstring("WARN  logger dropped "));
}
