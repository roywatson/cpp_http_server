#pragma once

#include "http/server.hpp"

#include <csignal>

namespace app {

/// Stops a Server gracefully on SIGINT or SIGTERM, for as long as it exists.
///
/// The first signal calls Server::stop(), which is async-signal-safe: run()
/// stops accepting, lets requests in progress finish and returns. A second
/// signal, for a shutdown that is taking too long, exits immediately with
/// the conventional status 128 + signal number.
///
/// Only one instance may exist at a time, because signal handlers are
/// process-wide. The previous handlers are restored on destruction.
class ShutdownSignals {
public:
    explicit ShutdownSignals(http::Server& server);
    ~ShutdownSignals();

    ShutdownSignals(const ShutdownSignals&) = delete;
    ShutdownSignals& operator=(const ShutdownSignals&) = delete;
    ShutdownSignals(ShutdownSignals&&) = delete;
    ShutdownSignals& operator=(ShutdownSignals&&) = delete;

private:
    struct sigaction previous_int_{};
    struct sigaction previous_term_{};
};

} // namespace app
