#include "http/task.hpp"

#include <catch2/catch_test_macros.hpp>

#include <coroutine>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using http::Task;

namespace {

Task<int> answer() {
    co_return 42;
}

Task<int> add(int a, int b) {
    const int x = co_await [](int v) -> Task<int> {
        co_return v;
    }(a);
    co_return x + b;
}

Task<std::string> fails() {
    throw std::runtime_error("boom");
    co_return "unreachable"; // NOLINT: makes this a coroutine
}

Task<int> catches() {
    try {
        static_cast<void>(co_await fails());
    } catch (const std::runtime_error& e) {
        co_return std::string{e.what()} == "boom" ? 1 : 0;
    }
    co_return -1;
}

/// A hand-driven awaitable, standing in for the event loop: it records the
/// suspended coroutine, and the test resumes it.
struct Gate {
    std::coroutine_handle<> waiter;
    int value = 0;

    struct Awaiter {
        Gate& gate;

        // NOLINTNEXTLINE(readability-convert-member-functions-to-static): coroutine protocol
        [[nodiscard]] bool await_ready() const noexcept { return false; }

        void await_suspend(std::coroutine_handle<> handle) noexcept { gate.waiter = handle; }

        [[nodiscard]] int await_resume() const noexcept { return gate.value; }
    };

    Awaiter operator co_await() noexcept { return Awaiter{*this}; }

    void open(int v) {
        value = v;
        std::exchange(waiter, {}).resume();
    }
};

Task<int> wait_twice(Gate& gate) {
    const int first = co_await gate;
    const int second = co_await gate;
    co_return first + second;
}

Task<int> nested_wait(Gate& gate) {
    co_return co_await wait_twice(gate) * 10;
}

// Recursive on purpose: a deep chain of tasks awaiting tasks.
Task<int> count_down(int n) { // NOLINT(misc-no-recursion)
    if (n == 0) {
        co_return 0;
    }
    co_return 1 + co_await count_down(n - 1);
}

} // namespace

TEST_CASE("Task is lazy and yields its value when started", "[task]") {
    Task<int> task = answer();
    CHECK(task.valid());
    CHECK_FALSE(task.done()); // Nothing has run yet.
    task.start();
    REQUIRE(task.done());
    CHECK(task.result() == 42);
}

TEST_CASE("Task can await other tasks", "[task]") {
    Task<int> task = add(2, 3);
    task.start();
    REQUIRE(task.done());
    CHECK(task.result() == 5);
}

TEST_CASE("Task passes exceptions to its awaiter", "[task]") {
    Task<std::string> failing = fails();
    failing.start();
    REQUIRE(failing.done());
    CHECK_THROWS_AS(failing.result(), std::runtime_error);

    Task<int> catching = catches();
    catching.start();
    REQUIRE(catching.done());
    CHECK(catching.result() == 1);
}

TEST_CASE("Task resumes where an external event left it", "[task]") {
    Gate gate;
    Task<int> task = nested_wait(gate);
    task.start();
    CHECK_FALSE(task.done()); // Suspended inside wait_twice, two levels down.

    gate.open(1);
    CHECK_FALSE(task.done());
    gate.open(2);
    REQUIRE(task.done());
    CHECK(task.result() == 30);
}

TEST_CASE("Task frees a coroutine that never finishes", "[task]") {
    // Under ASan, a leaked frame (and the string it holds) would be reported.
    Gate gate;
    {
        Task<int> task = [](Gate& g, std::unique_ptr<std::string> owned) -> Task<int> {
            static_cast<void>(co_await g);
            co_return static_cast<int>(owned->size());
        }(gate, std::make_unique<std::string>("held by the frame"));
        task.start();
        CHECK_FALSE(task.done());
    }
    CHECK(gate.waiter); // Still pointing at the destroyed frame; never resumed.
}

TEST_CASE("Task chains don't grow the stack", "[task]") {
    // Each level finishes by transferring to its awaiter rather than
    // returning through a call, so deep chains don't overflow the stack.
#ifndef __clang__
    // GCC turns symmetric transfer into a tail call only at -O2 and above,
    // and these tests also run unoptimized and with sanitizers.
    SKIP("GCC guarantees symmetric transfer only at -O2 and above");
#endif
    Task<int> task = count_down(100'000);
    task.start();
    REQUIRE(task.done());
    CHECK(task.result() == 100'000);
}

TEST_CASE("Task is move-only and keeps ownership when moved", "[task]") {
    Task<int> a = answer();
    Task<int> b = std::move(a);
    CHECK_FALSE(a.valid()); // NOLINT(bugprone-use-after-move): checking the moved-from state
    b.start();
    CHECK(b.result() == 42);

    std::vector<Task<int>> tasks;
    tasks.push_back(answer());
    tasks.push_back(answer());
    for (Task<int>& task : tasks) {
        task.start();
        CHECK(task.result() == 42);
    }
}
