#include "http/thread_pool.hpp"

#include <algorithm>

namespace http {

ThreadPool::ThreadPool(std::size_t threads, std::size_t queue_capacity)
    : capacity_{std::max<std::size_t>(queue_capacity, 1)} {
    const std::size_t count = std::max<std::size_t>(threads, 1);
    workers_.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        workers_.emplace_back([this](const std::stop_token& stop) { worker_loop(stop); });
    }
}

ThreadPool::~ThreadPool() {
    {
        const std::scoped_lock lock{mutex_};
        stopping_ = true;
    }
    // Request stop on every worker before joining any of them, so all
    // running tasks see the request at once rather than one by one.
    for (std::jthread& worker : workers_) {
        worker.request_stop();
    }
    workers_.clear(); // Joins.
}

void ThreadPool::worker_loop(const std::stop_token& stop) noexcept {
    for (;;) {
        Job task;
        {
            std::unique_lock lock{mutex_};
            // Wakes for new work or a stop request. Queued work is drained
            // even after stop is requested; the wait returns false only when
            // stop was requested and the queue is empty.
            if (!ready_.wait(lock, stop, [this] { return !queue_.empty(); })) {
                return;
            }
            task = std::move(queue_.front());
            queue_.pop_front();
            queued_.store(queue_.size(), std::memory_order_relaxed);
        }
        task(stop);
        outstanding_.fetch_sub(1, std::memory_order_relaxed);
    }
}

} // namespace http
