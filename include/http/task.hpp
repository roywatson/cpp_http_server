#pragma once

#include <coroutine>
#include <exception>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace http {

template <typename T = void>
class Task;

namespace detail {

/// What every Task promise has: where to continue when the coroutine
/// finishes, and the exception it finished with, if any.
struct TaskPromiseBase {
    /// Resumed when the coroutine finishes: the coroutine awaiting this task,
    /// or nothing for a task started with Task::start().
    std::coroutine_handle<> continuation = std::noop_coroutine();
    std::exception_ptr exception;

    /// Lazy: the body doesn't run until the task is awaited or started.
    // The coroutine protocol calls these through an object, so they stay
    // non-static members even where they use no state.
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    [[nodiscard]] std::suspend_always initial_suspend() const noexcept { return {}; }

    struct FinalAwaiter {
        // NOLINTNEXTLINE(readability-convert-member-functions-to-static): coroutine protocol
        [[nodiscard]] bool await_ready() const noexcept { return false; }

        /// Symmetric transfer: returning the continuation lets the compiler
        /// jump to it rather than calling resume() inside this frame, so a
        /// chain of tasks awaiting tasks needn't grow the stack. That needs a
        /// tail call, which Clang emits at every optimization level but GCC
        /// only at -O2 and above (and not with sanitizers). Code that may run
        /// long chains without suspending shouldn't rely on it; see
        /// EventLoop::serve().
        template <typename Promise>
        [[nodiscard]] std::coroutine_handle<>
        await_suspend(std::coroutine_handle<Promise> finished) const noexcept {
            return finished.promise().continuation;
        }

        void await_resume() const noexcept {}
    };

    /// Suspends at the end rather than destroying the frame, so the owning
    /// Task can still read the result. The Task destroys the frame.
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static): coroutine protocol
    [[nodiscard]] FinalAwaiter final_suspend() const noexcept { return {}; }

    void unhandled_exception() noexcept { exception = std::current_exception(); }

    void rethrow_if_failed() const {
        if (exception) {
            std::rethrow_exception(exception);
        }
    }
};

template <typename T>
struct TaskPromise : TaskPromiseBase {
    std::optional<T> value;

    Task<T> get_return_object() noexcept;

    template <typename U>
        requires std::is_convertible_v<U&&, T>
    void return_value(U&& result) {
        value.emplace(std::forward<U>(result));
    }

    T take_result() {
        rethrow_if_failed();
        if (!value.has_value()) {
            throw std::logic_error("Task result read before the task finished");
        }
        return std::move(*value);
    }
};

template <>
struct TaskPromise<void> : TaskPromiseBase {
    Task<void> get_return_object() noexcept;

    void return_void() const noexcept {}

    void take_result() const { rethrow_if_failed(); }
};

} // namespace detail

/// A lazily started coroutine that produces a T (or nothing).
///
///     Task<int> answer() { co_return 42; }
///     Task<void> caller() { int n = co_await answer(); ... }
///
/// - Awaiting a Task starts it; the awaiter resumes when it finishes, with
///   its result or its exception.
/// - The Task owns the coroutine frame and destroys it, so a coroutine that
///   is suspended forever is still freed when its Task goes away.
/// - A top-level task (one nobody awaits) is run with start() and resumed
///   by whatever it waits on; done() and result() report how it ended.
///
/// Move-only. Not thread-safe: a task is resumed by one thread at a time.
template <typename T>
class [[nodiscard]] Task {
public:
    using promise_type = detail::TaskPromise<T>;
    using Handle = std::coroutine_handle<promise_type>;

    Task() noexcept = default;

    explicit Task(Handle handle) noexcept
        : handle_{handle} {}

    Task(Task&& other) noexcept
        : handle_{std::exchange(other.handle_, {})} {}

    Task& operator=(Task&& other) noexcept {
        if (this != &other) {
            destroy();
            handle_ = std::exchange(other.handle_, {});
        }
        return *this;
    }

    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;

    ~Task() { destroy(); }

    /// Whether the task holds a coroutine at all.
    [[nodiscard]] bool valid() const noexcept { return static_cast<bool>(handle_); }

    /// Whether the coroutine has run to completion (or failed).
    [[nodiscard]] bool done() const noexcept { return handle_ && handle_.done(); }

    /// Runs a top-level task until its first suspension (or its end).
    void start() { handle_.resume(); }

    /// A finished task's result; rethrows the exception it ended with.
    decltype(auto) result() { return handle_.promise().take_result(); }

    // Awaitable: `co_await task` starts the task and resumes the awaiter
    // with its result when it finishes.

    [[nodiscard]] bool await_ready() const noexcept { return false; }

    [[nodiscard]] std::coroutine_handle<> await_suspend(std::coroutine_handle<> awaiter) noexcept {
        handle_.promise().continuation = awaiter;
        return handle_; // Symmetric transfer into the task's body.
    }

    decltype(auto) await_resume() { return handle_.promise().take_result(); }

private:
    void destroy() noexcept {
        if (handle_) {
            handle_.destroy();
            handle_ = {};
        }
    }

    Handle handle_;
};

namespace detail {

template <typename T>
Task<T> TaskPromise<T>::get_return_object() noexcept {
    return Task<T>{std::coroutine_handle<TaskPromise<T>>::from_promise(*this)};
}

inline Task<void> TaskPromise<void>::get_return_object() noexcept {
    return Task<void>{std::coroutine_handle<TaskPromise<void>>::from_promise(*this)};
}

} // namespace detail

} // namespace http
