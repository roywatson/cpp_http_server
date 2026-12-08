#include "shutdown_signals.hpp"

#include <atomic>
#include <cerrno>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace app {

namespace {

// A signal handler can only reach the server through a global. Lock-free
// atomics are the only shared state a handler may safely touch.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<http::Server*> active_server{nullptr};
std::atomic<int> signals_received{0};
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

static_assert(std::atomic<http::Server*>::is_always_lock_free);
static_assert(std::atomic<int>::is_always_lock_free);

constexpr int signal_exit_base = 128;

extern "C" void handle_shutdown_signal(int signal) {
    // Only async-signal-safe calls from here on: atomics, Server::stop() and _exit().
    const int saved_errno = errno; // The interrupted code may be about to read errno.
    if (signals_received.fetch_add(1) > 0) {
        ::_exit(signal_exit_base + signal);
    }
    if (http::Server* server = active_server.load()) {
        server->stop();
    }
    errno = saved_errno;
}

void install(int signal, struct sigaction& previous) {
    struct sigaction action{};
    action.sa_handler = handle_shutdown_signal;
    sigemptyset(&action.sa_mask);
    // SA_RESTART resumes interrupted system calls where possible; the
    // server's poll() loop handles EINTR either way.
    action.sa_flags = SA_RESTART;
    if (::sigaction(signal, &action, &previous) != 0) {
        throw std::system_error(errno, std::generic_category(), "sigaction");
    }
}

} // namespace

ShutdownSignals::ShutdownSignals(http::Server& server) {
    http::Server* expected = nullptr;
    if (!active_server.compare_exchange_strong(expected, &server)) {
        throw std::logic_error("only one ShutdownSignals may exist at a time");
    }
    signals_received.store(0);
    try {
        install(SIGINT, previous_int_);
        install(SIGTERM, previous_term_);
    } catch (...) {
        ::sigaction(SIGINT, &previous_int_, nullptr);
        active_server.store(nullptr);
        throw;
    }
}

ShutdownSignals::~ShutdownSignals() {
    // Restore the handlers before forgetting the server, so a late signal
    // never finds a handler with no server to stop.
    ::sigaction(SIGINT, &previous_int_, nullptr);
    ::sigaction(SIGTERM, &previous_term_, nullptr);
    active_server.store(nullptr);
}

} // namespace app
