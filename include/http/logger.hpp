#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace http {

enum class LogLevel { Debug, Info, Warning, Error };

[[nodiscard]] std::string_view to_string(LogLevel level) noexcept;

struct LoggerOptions {
    LogLevel min_level = LogLevel::Info;
    /// Lines waiting to be written. When full, new lines are dropped (and
    /// counted) rather than blocking the caller.
    std::size_t max_pending = 65536;
    /// Prefix each line with a UTC timestamp, e.g. "2024-01-15T14:39:57.123Z".
    bool timestamps = true;
};

/// A thread-safe logger that writes on a background thread.
///
/// Callers format their line on their own thread, then only append it to a
/// queue under a mutex. The writer thread takes the whole queue at once,
/// writes it, and flushes once per batch. A request thread never waits for
/// I/O, and a burst of lines costs one flush rather than one each.
///
/// If the sink can't keep up and the queue is full, lines are dropped rather
/// than slowing the server down. The writer then reports how many were lost.
class Logger {
public:
    /// Logs to `sink`, which must stay open for the Logger's lifetime. The
    /// Logger doesn't close it.
    explicit Logger(std::FILE* sink, LoggerOptions options = {});

    /// Writes every line still queued, then flushes.
    ~Logger();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
    Logger(Logger&&) = delete;
    Logger& operator=(Logger&&) = delete;

    template <typename... Args>
    void log(LogLevel level, std::format_string<Args...> format, Args&&... args) {
        if (enabled(level)) {
            enqueue(format_line(level, std::format(format, std::forward<Args>(args)...)));
        }
    }

    template <typename... Args>
    void debug(std::format_string<Args...> format, Args&&... args) {
        log(LogLevel::Debug, format, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void info(std::format_string<Args...> format, Args&&... args) {
        log(LogLevel::Info, format, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void warning(std::format_string<Args...> format, Args&&... args) {
        log(LogLevel::Warning, format, std::forward<Args>(args)...);
    }

    template <typename... Args>
    void error(std::format_string<Args...> format, Args&&... args) {
        log(LogLevel::Error, format, std::forward<Args>(args)...);
    }

    [[nodiscard]] bool enabled(LogLevel level) const noexcept {
        return level >= options_.min_level;
    }

    /// Blocks until every line queued so far has been written and flushed.
    void flush();

    /// Total lines dropped because the queue was full.
    [[nodiscard]] std::uint64_t dropped() const noexcept {
        return dropped_total_.load(std::memory_order_relaxed);
    }

private:
    [[nodiscard]] std::string format_line(LogLevel level, std::string_view message) const;
    void enqueue(std::string line);
    void writer_loop(const std::stop_token& stop);
    void write_batch(const std::vector<std::string>& batch);

    std::FILE* sink_;
    const LoggerOptions options_;

    std::mutex mutex_;
    std::condition_variable_any work_ready_;
    std::condition_variable_any batch_written_;
    std::vector<std::string> pending_;
    std::uint64_t enqueued_{0};           ///< Lines accepted so far; guarded by mutex_.
    std::uint64_t written_{0};            ///< Lines written so far; guarded by mutex_.
    std::uint64_t dropped_unreported_{0}; ///< Guarded by mutex_.
    std::atomic<std::uint64_t> dropped_total_{0};

    // Declared last: the writer uses the members above, so it must start
    // after them and stop before them.
    std::jthread writer_;
};

} // namespace http
