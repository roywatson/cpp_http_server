#include "http/logger.hpp"

#include <chrono>

namespace http {

std::string_view to_string(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Debug:
        return "DEBUG";
    case LogLevel::Info:
        return "INFO";
    case LogLevel::Warning:
        return "WARN";
    case LogLevel::Error:
        return "ERROR";
    }
    return "?";
}

Logger::Logger(std::FILE* sink, LoggerOptions options)
    : sink_{sink}
    , options_{options}
    , writer_{[this](const std::stop_token& stop) { writer_loop(stop); }} {}

Logger::~Logger() {
    writer_.request_stop();
    writer_.join(); // The writer drains the queue before it exits.
}

void Logger::flush() {
    std::unique_lock lock{mutex_};
    const std::uint64_t target = enqueued_;
    batch_written_.wait(lock, [&] { return written_ >= target; });
}

std::string Logger::format_line(LogLevel level, std::string_view message) const {
    if (!options_.timestamps) {
        return std::format("{:<5} {}\n", to_string(level), message);
    }
    const auto now =
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    return std::format("{:%FT%T}Z {:<5} {}\n", now, to_string(level), message);
}

void Logger::enqueue(std::string line) {
    {
        const std::scoped_lock lock{mutex_};
        if (pending_.size() >= options_.max_pending) {
            ++dropped_unreported_;
            dropped_total_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        pending_.push_back(std::move(line));
        ++enqueued_;
    }
    work_ready_.notify_one();
}

void Logger::writer_loop(const std::stop_token& stop) {
    std::vector<std::string> batch;
    for (;;) {
        std::uint64_t dropped = 0;
        {
            std::unique_lock lock{mutex_};
            // Returns false only when stop was requested and nothing is left,
            // so the queue is always drained before the thread exits.
            if (!work_ready_.wait(
                    lock, stop, [this] { return !pending_.empty() || dropped_unreported_ > 0; })) {
                break;
            }
            batch.swap(pending_);
            dropped = std::exchange(dropped_unreported_, 0);
        }

        if (dropped > 0) {
            batch.push_back(format_line(
                LogLevel::Warning, std::format("logger dropped {} lines (queue full)", dropped)));
        }
        write_batch(batch);

        {
            const std::scoped_lock lock{mutex_};
            written_ += batch.size() - (dropped > 0 ? 1 : 0);
        }
        batch_written_.notify_all();
        batch.clear(); // Keeps the capacity for the next batch.
    }
    static_cast<void>(std::fflush(sink_));
}

void Logger::write_batch(const std::vector<std::string>& batch) {
    for (const std::string& line : batch) {
        // A failed write has nowhere to be reported; logging must not take
        // the server down.
        static_cast<void>(std::fwrite(line.data(), 1, line.size(), sink_));
    }
    static_cast<void>(std::fflush(sink_));
}

} // namespace http
