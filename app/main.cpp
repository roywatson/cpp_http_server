#include "http/logger.hpp"
#include "http/middleware.hpp"
#include "http/request.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "http/server.hpp"
#include "http/static_files.hpp"
#include "http/tls.hpp"
#include "http/url.hpp"
#include "http/version.hpp"
#include "options.hpp"
#include "shutdown_signals.hpp"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace {

// Writes to stderr with std::fputs, which can't throw. This is best effort:
// if writing to stderr fails there is nothing more to do, so the results are
// discarded on purpose.
void report_fatal(const char* message) noexcept {
    static_cast<void>(std::fputs("fatal: ", stderr));
    static_cast<void>(std::fputs(message, stderr));
    static_cast<void>(std::fputs("\n", stderr));
}

// ---- Example routes ---------------------------------------------------------

/// Describes the request back to the client, which is handy with curl.
http::Response echo(const http::Request& request) {
    std::string out = std::format("{} {} {}\n", http::to_string(request.method), request.path,
                                  http::to_string(request.version));
    const auto sink = std::back_inserter(out);

    if (const auto params = http::parse_query(request.query); params && !params->empty()) {
        out += "\nquery:\n";
        for (const auto& [name, value] : *params) {
            std::format_to(sink, "  {} = {}\n", name, value);
        }
    }
    out += "\nheaders:\n";
    for (const auto& [name, value] : request.headers) {
        std::format_to(sink, "  {}: {}\n", name, value);
    }
    if (!request.body.empty()) {
        std::format_to(sink, "\nbody ({} bytes):\n{}\n", request.body.size(), request.body);
    }
    if (!request.trailers.empty()) {
        out += "\ntrailers:\n";
        for (const auto& [name, value] : request.trailers) {
            std::format_to(sink, "  {}: {}\n", name, value);
        }
    }
    return http::Response::text(http::Status::Ok, std::move(out));
}

/// Streams `count` numbered lines, produced one at a time while they are
/// sent: chunked to HTTP/1.1 clients, ended by closing for HTTP/1.0.
http::Response count_lines(const http::Request& /*request*/, const http::PathParams& params) {
    constexpr std::size_t max_lines = 1'000'000;
    const std::string_view text = params.get("count").value_or("");
    std::size_t count = 0;
    const char* const last = std::to_address(text.end());
    const auto [end, ec] = std::from_chars(std::to_address(text.begin()), last, count);
    if (ec != std::errc{} || end != last || count > max_lines) {
        return http::Response::text(http::Status::NotFound,
                                    std::format("expected a count up to {}\n", max_lines));
    }
    return http::Response::streaming(
        http::Status::Ok, "text/plain; charset=utf-8",
        [count, line = std::size_t{0}]() mutable -> std::optional<std::string> {
            if (line == count) {
                return std::nullopt;
            }
            return std::format("line {} of {}\n", ++line, count);
        });
}

http::Router make_router(const app::Options& options, http::Logger& log) {
    http::Router router;

    // Middleware wraps every request, in the order added: timing outermost,
    // so it includes the other layers, compression among them.
    router.use(http::server_timing());
    if (options.compression) {
        router.use(http::compression());
    }
    if (!options.cors_origins.empty()) {
        router.use(http::cors({
            .allowed_origins = options.cors_origins,
            .allowed_methods = {http::Method::Get, http::Method::Head, http::Method::Post},
            .allowed_headers = {"Content-Type"},
            .exposed_headers = {"ETag", "Server-Timing"},
        }));
        log.info("allowing cross-origin requests from {}", options.cors_origins.size() == 1
                                                               ? options.cors_origins.front()
                                                               : "several origins");
    }

    router.get("/hello/{name}", [](const http::Request&, const http::PathParams& params) {
        return http::Response::text(http::Status::Ok,
                                    std::format("Hello, {}!\n", params.get("name").value_or("")));
    });

    router.get("/echo", echo);
    router.post("/echo", echo);
    router.get("/count/{count}", count_lines);

    // Everything else comes from the document root. The routes above are more
    // specific than the catch-all, so they take precedence.
    if (std::filesystem::is_directory(options.root)) {
        http::StaticFiles files{options.root, {.directory_listing = options.directory_listing}};
        log.info("serving files from {}", files.root().string());
        router.get("/{path...}", std::move(files));
    } else {
        log.warning("'{}' is not a directory, so no static files are served",
                    options.root.string());
    }

    return router;
}

http::ServerConfig make_config(const app::Options& options, http::Logger& log) {
    http::ServerConfig config;
    config.host = options.host;
    config.port = options.port;
    config.threads = options.threads;
    config.queue_capacity = options.queue;
    config.io = options.io;
    config.loops = options.loops;
    config.max_connections = options.max_connections;
    if (!options.tls_certificate.empty()) {
        // Throws TlsError, naming the file, if the certificate or key won't load.
        config.tls = http::make_tls_context(
            {.certificate_chain = options.tls_certificate, .private_key = options.tls_key});
        log.info("serving HTTPS as {}", config.tls->subject());
    }

    // The server calls these from its worker or loop threads; Logger is thread-safe
    // and never blocks on I/O. `log` outlives the server, so capturing it by
    // reference is safe.
    if (options.access_log) {
        config.on_access = [&log](const http::AccessLogEntry& entry) {
            log.info("\"{} {}\" {} {} {:.3f}ms", entry.method, entry.target,
                     http::code(entry.status), entry.bytes_sent,
                     static_cast<double>(entry.duration.count()) / 1000.0);
        };
    }
    config.on_error = [&log](std::string_view message) {
        log.error("{}", message);
    };
    return config;
}

int run(const app::Options& options) {
    http::Logger log{stdout, {.min_level = options.log_level}};

    http::Server server{make_config(options, log), make_router(options, log)};
    const app::ShutdownSignals signals{server};

    const std::string model = options.io == http::IoModel::Threads
                                  ? std::format("{} threads", options.threads)
                                  : std::format("{} event loops", options.loops);
    log.info("cpp_http_server {} listening on {}://{}:{} ({})", http::version(),
             options.tls_certificate.empty() ? "http" : "https", options.host, server.port(),
             model);
    server.run();
    log.info("stopped");
    return EXIT_SUCCESS;
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        const std::span<char*> raw_args{argv, static_cast<std::size_t>(argc)};
        const std::vector<std::string_view> args(std::next(raw_args.begin()), raw_args.end());

        const app::ParseResult parsed = app::parse_options(args);
        if (const auto* exit = std::get_if<app::Exit>(&parsed)) {
            std::FILE* out = exit->status == 0 ? stdout : stderr;
            static_cast<void>(std::fputs(exit->message.c_str(), out));
            return exit->status;
        }
        return run(std::get<app::Options>(parsed));
    } catch (const std::exception& e) {
        report_fatal(e.what());
    } catch (...) {
        report_fatal("unknown exception");
    }
    return EXIT_FAILURE;
}
