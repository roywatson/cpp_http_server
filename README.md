# cpp_http_server

A small HTTP/1.1 server and library in modern C++20, written directly against POSIX sockets. It supports keep-alive and pipelining, chunked transfer coding, routing, middleware, conditional requests, gzip compression, static files and HTTPS, and it runs on macOS (kqueue) and Linux (epoll).

This project is a portfolio piece, built to show three things in one codebase that a reviewer can read in an afternoon: idiomatic modern C++, networking at the socket level, and concurrency. It was built in planned phases ([docs/implementation_plan.md](docs/implementation_plan.md)), each one tested, fuzzed, run under sanitizers and benchmarked before the next began. The goal is not feature count. It is to show what a network server needs in order to be trustworthy: a parser that gives the same answer however the bytes arrive, no room for request smuggling, bounded resources for slow and hostile clients, load shedding that doesn't punish well-behaved ones, and a clean shutdown.

A request goes through these steps, the same way in both I/O models:

- **Accept** - take the connection, or answer `503` with `Retry-After` if there is no room for it (with TLS, close it instead).
- **Read** - read and parse the request incrementally, within an idle timeout and a deadline for the whole request. Malformed or oversized input gets the matching `4xx`.
- **Handle** - run the middleware chain and the router, which picks the most specific route, or answers `404` or `405`.
- **Write** - serialize the response, framed by `Content-Length` or chunked coding, and write it, however slowly the client reads.
- **Repeat or close** - keep the connection for the next request, or close it gracefully so the response isn't lost to a reset.

This is the `core` version: 1.0.1, where the implementation plan was complete, plus two security fixes released as 1.0.2 (a directory redirect that could send a browser to another host, and CORS that allowed credentials for any origin). Development continued afterwards (streamed static files, range requests, HTTP/2, asynchronous handlers and WebSockets) until the library had doubled in size, past what a reviewer can read in an afternoon. Rather than present all of it, this repository presents the version that meets the project's original goal.

There is no networking library and no web framework. The only runtime dependencies are zlib (for gzip) and OpenSSL (for HTTPS). Catch2 is used for the tests.

---

## Running the project

Requires:

- A C++20 compiler (Apple Clang 15+, Clang 16+ or GCC 13+)
- CMake 3.25+ and Ninja
- zlib, with its headers: part of the macOS SDK; on Debian and Ubuntu, `zlib1g-dev`
- OpenSSL 3.0 or later, with its headers: on macOS `brew install openssl` (found without adding it to your PATH; set `OPENSSL_ROOT_DIR` to use another), on Debian and Ubuntu `libssl-dev`
- Optional: `clang-tidy`, `clang-format`, and LLVM Clang for fuzzing (Apple's Clang and GCC don't ship libFuzzer). On macOS, `brew install llvm` provides all three, and the build finds them without adding them to your PATH.

Catch2 is downloaded automatically at configure time.

```sh
cmake --workflow --preset release
./build/release/app/cpp_http_server        # listens on http://127.0.0.1:8080
```

Run it from the project root, where it finds `www/`, or point `--root` elsewhere. Ctrl-C stops the server gracefully: it stops accepting connections, closes idle ones, and finishes requests in progress, including one still arriving. A second Ctrl-C exits at once.

| Flag | Default | Meaning |
|---|---|---|
| `--host ADDRESS` | `127.0.0.1` | IPv4 address to listen on; `0.0.0.0` for all interfaces |
| `-p`, `--port PORT` | `8080` | Port to listen on; `0` for any free port |
| `--root DIR` | `www` | Directory to serve files from |
| `--list-dirs` | off | List the files in directories without an `index.html` |
| `--no-gzip` | off | Don't compress responses, even for clients that accept gzip |
| `--tls-cert FILE` | | Serve HTTPS: the certificate chain, PEM (needs `--tls-key`) |
| `--tls-key FILE` | | The certificate's private key, PEM, unencrypted |
| `--cors ORIGIN` | | Let scripts from `ORIGIN` read responses; repeat for more origins, or give `*` for any |
| `--io MODEL` | `threads` | `threads`: a thread pool, one connection per worker. `events`: kqueue/epoll event loops, one per thread |
| `-t`, `--threads N` | 2 x cores, at least 4 | With `--io threads`: worker threads |
| `--queue N` | `256` | With `--io threads`: connections waiting for a worker before new ones get `503` |
| `--loops N` | one per core | With `--io events`: event loops, each on its own thread |
| `--max-connections N` | `10000` | With `--io events`: open connections before new ones get `503` |
| `--log-level LEVEL` | `info` | `debug`, `info`, `warn` or `error` |
| `--no-access-log` | off | Don't log a line per request |

### Trying it

Open http://127.0.0.1:8080/ in a browser, or in another terminal:

```sh
curl localhost:8080/                       # www/index.html
curl -i localhost:8080/about               # 301 to /about/
curl --path-as-is -i localhost:8080/../README.md   # 403: can't leave www/
curl localhost:8080/hello/Ada              # path parameter
curl "localhost:8080/echo?q=a+b"           # echoes method, query and headers
curl -d 'some data' localhost:8080/echo    # echoes the body too
curl -H 'Transfer-Encoding: chunked' -d 'some data' localhost:8080/echo  # sent chunked
curl --raw localhost:8080/count/3          # a streamed response, chunks shown
curl localhost:8080/css/                   # a listing, if started with --list-dirs
curl --compressed -i localhost:8080/count/100   # gzipped and streamed
curl -I localhost:8080/hello/Ada           # HEAD is served by the GET route
curl -i -H "If-Modified-Since: $(date -u '+%a, %d %b %Y %H:%M:%S GMT')" \
     localhost:8080/                       # 304: the cached copy is current
curl -i -X DELETE localhost:8080/echo      # 405 with an Allow header
```

Every response carries a `Server-Timing` header (shown in browsers' developer tools). Started with `--cors https://app.example`, the server also answers CORS preflight requests from that origin:

```sh
curl -i -X OPTIONS -H 'Origin: https://app.example' \
     -H 'Access-Control-Request-Method: POST' localhost:8080/echo   # 204
```

### HTTPS

Make a self-signed certificate for localhost (in `dev-cert/`, which git ignores) and start the server with it:

```sh
scripts/make-dev-cert.sh
./build/release/app/cpp_http_server --tls-cert dev-cert/cert.pem --tls-key dev-cert/key.pem
curl --cacert dev-cert/cert.pem https://localhost:8080/hello/Ada
```

macOS's own `curl` (built with LibreSSL 3.3.6) fails TLS 1.3 handshakes with servers using OpenSSL 4, OpenSSL's own test server included. Add `--tls-max 1.2`, or use Homebrew's curl.

---

## Using the library

Routes are registered on an `http::Router` and served by an `http::Server` (see `app/main.cpp`):

```cpp
http::Router router;
router.get("/hello/{name}", [](const http::Request&, const http::PathParams& params) {
    return http::Response::text(http::Status::Ok,
                                std::format("Hello, {}!\n", params.get("name").value_or("")));
});
router.get("/{path...}", http::StaticFiles{"www"});   // everything else

// Layers around every request, outermost first.
router.use(http::server_timing());
router.use(http::cors({.allowed_origins = {"https://app.example"}}));
router.use([](const http::Request& request, http::Next next) {
    http::Response response = next(request);
    response.headers.set("X-Frame-Options", "DENY");
    return response;
});

http::Server server{http::ServerConfig{}, std::move(router)};
server.run();
```

Handler and middleware signatures are checked by concepts at the `get()` or `use()` call, so a wrong lambda fails to compile there, with the concept named in the error. Handlers and middleware are called concurrently from the server's threads, so they must be thread-safe.

---

## Features

- **HTTP/1.1:** an incremental request parser with size limits and protection against request smuggling, keep-alive and pipelining, `HEAD`, and `400`/`404`/`405`/`408`/`413`/`431`/`501`/`505` errors.
- **Chunked transfer coding:** chunked request bodies are decoded strictly, and handlers can stream a response of unknown length, sent chunked (or ended by closing, for HTTP/1.0) ([docs/chunked_encoding.md](docs/chunked_encoding.md)).
- **Conditional requests:** `If-None-Match`, `If-Modified-Since`, `If-Match` and `If-Unmodified-Since`, evaluated in RFC 9110's order, answered with `304 Not Modified` or `412 Precondition Failed` ([docs/conditional_requests.md](docs/conditional_requests.md)).
- **Routing:** path parameters (`/users/{id}`) and catch-alls (`/{path...}`). The most specific route wins. `405` responses carry an `Allow` header.
- **Middleware:** layers around every request (`router.use(...)`), with CORS and `Server-Timing` built in ([docs/middleware.md](docs/middleware.md)).
- **HTTPS:** TLS 1.2 and 1.3 through OpenSSL, on both I/O models, with ALPN and non-blocking handshakes in the event loops ([docs/tls.md](docs/tls.md)).
- **gzip compression:** text-like responses are gzipped for clients that accept it, streamed ones piece by piece, with `Vary` and weakened `ETag`s so caches and revalidation stay correct ([docs/compression.md](docs/compression.md)).
- **Static files:** MIME types, `index.html`, redirects that add a trailing slash to directories, and `ETag` and `Last-Modified` validators, so a browser revalidating its cache gets a `304` without the file being read. Optional directory listings, with untrusted file names escaped ([docs/directory_listings.md](docs/directory_listings.md)). Requests can't leave the document root: `..` segments are refused, and symlinks that point outside the root get `403`.
- **Two I/O models, chosen at startup:** a `std::jthread` pool with blocking sockets, or event loops over non-blocking sockets in which each connection is a C++20 coroutine (see below).
- **Timeouts:** idle connections, a deadline for each whole request (which stops slow-drip clients), and slow readers.
- **Operations:** command-line flags, an asynchronous access log, and graceful shutdown on `SIGINT`/`SIGTERM`.

---

## What this demonstrates

### A parser that doesn't care how the bytes arrive

`RequestParser` is an incremental state machine over a caller-owned buffer, with `std::string_view` throughout and limits set with designated initializers. The same bytes give the same requests and the same errors whether they arrive in one read or one byte at a time, and a fuzzer checks exactly that. Chunked framing is strict where leniency would let a proxy and the server disagree about where a request ends: both `Transfer-Encoding` and `Content-Length`, bare line endings in chunked framing, and malformed chunk extensions all get `400`. Trailers never merge into the headers.

### Two I/O models, side by side

Both models share the parser, router, response serializer and timeout rules, and the same integration tests run against both.

- **Threads:** an accept loop hands each connection to an `http::ThreadPool`. A worker serves the connection's requests one after another, with blocking I/O, until it closes or goes idle. Handlers may block. A full queue gets `503` with `Retry-After`.
- **Events:** each of `ServerConfig::loops` threads runs a reactor (`detail::EventLoop`), and all of them accept from the same listening socket; a connection stays on the loop that accepted it. A `Poller` (kqueue or epoll, chosen at build time, with no virtual calls) reports which sockets are ready. Thousands of idle connections cost memory rather than threads, but a slow handler stalls every connection on its loop.

With few clients the two are close. With many, the event loops are 3 to 4 times faster, because the thread pool has to give up keep-alive once clients outnumber workers ([docs/benchmarks.md](docs/benchmarks.md)). The thread pool stays the default, because it is the safe choice for handlers that block.

### Coroutines instead of a hand-written state machine

Each event-loop connection is a coroutine written top to bottom like the blocking code: read a request, handle it, send the response, repeat. Where blocking code would wait, it does `co_await wait(connection, interest, deadline)`, and the loop resumes it when the socket is ready or the deadline passes. All deadlines are kept in one ordered set, which tells the loop how long it may sleep. `Task<T>` is a small lazy coroutine type with symmetric transfer and exceptions carried to the awaiter.

Symmetric transfer avoids growing the stack only when the compiler emits a tail call, which GCC skips below `-O2`. A long run of pipelined requests that never has to wait could therefore overflow the stack, so a connection yields to the loop after any request it served without waiting. A test covers this. Benchmarked against the state-machine version it replaced, the coroutines cost nothing measurable.

### One event loop per core

Every loop accepts from the same non-blocking listening socket, and whichever gets there first takes the connection, so a busy loop naturally takes fewer. It behaves the same on macOS and Linux, unlike `SO_REUSEPORT`, which macOS accepts but doesn't balance. On Linux, `EPOLLEXCLUSIVE` wakes one loop per connection instead of all of them. Poller registrations use tokens that are never reused, so a stale event can't reach a new connection that got the same descriptor. The alternatives and measurements are in [docs/multi_reactor.md](docs/multi_reactor.md).

### Load shedding and graceful shutdown

As in Tomcat's blocking connector, the thread pool answers `Connection: close` while connections are waiting for a worker, so idle keep-alive clients can't starve new ones. Only saturation triggers it: a momentarily non-empty queue caused needless reconnects, and measuring the right thing raised connection reuse from 53% to 99%. A connection mid-TLS-handshake isn't counted as idle (the 1.0.1 fix).

`Server::stop()` is async-signal-safe: it sets an atomic flag and writes one byte to each event loop's wake-up socket (the self-pipe trick). `run()` closes the listener as soon as it stops accepting, so late clients are refused at once rather than left waiting.

### Static files that stay inside the root

Paths are checked lexically first (`..`, hidden files, NUL bytes), then canonicalized and compared with the root element by element, so `/srv/www2` doesn't count as inside `/srv/www`. Validators come from file metadata, so a `304` costs a `stat()` rather than a read.

### Caching that survives compression

Compressed responses carry `Vary: Accept-Encoding` exactly when the answer depends on it, and strong `ETag`s become weak, because gzipped bytes are a different representation. Revalidation still gets a `304`, and `If-Match` correctly refuses a compressed variant's tag.

### TLS behind one small interface

Both I/O models read and write through `detail::Transport`, which is a plain socket or a socket with an OpenSSL session, so the HTTP code is identical for HTTP and HTTPS and neither model knows about OpenSSL. A custom BIO over `Socket` keeps `MSG_NOSIGNAL`, so a departed client can't kill the process with `SIGPIPE`. The handshake happens on the first read, so a stalled handshake is timed out like an idle connection. The public headers don't include OpenSSL's.

### Design at a glance

| Component | What it shows |
|---|---|
| `Socket`, `Listener` | RAII over file descriptors, move-only types, `std::error_code` for expected failures and exceptions for setup errors |
| `RequestParser` | an incremental state machine over a caller-owned buffer, `std::string_view` throughout, limits set with designated initializers |
| `Router` | concepts that constrain handler signatures, type erasure, specificity ranking, a middleware chain that allocates nothing per request |
| `ThreadPool` | `std::jthread` and `std::stop_token`, `condition_variable_any` waits that respond to stop requests, a move-only task type |
| `Poller` | one interface over kqueue and epoll, with the backend chosen at build time (no virtual calls), level-triggered events, and tokens that are never reused |
| `Task<T>` | a lazy coroutine type: promise types, symmetric transfer between awaiting tasks, exceptions carried to the awaiter, a frame owned and freed by its `Task` |
| `EventLoop` | non-blocking I/O with one coroutine per connection, a custom awaitable that suspends on readiness or a deadline, backpressure on pipelining clients, deadlines in an ordered set |
| `Server` | the self-pipe trick, load shedding and backpressure, and event loops on `std::jthread`s that share nothing but the listener, the router and an atomic connection count |
| `Transport`, `TlsContext` | TLS behind one interface for both I/O models, a custom BIO, OpenSSL kept out of the public headers |
| `Logger` | batched writes on a background thread, never blocking the caller, dropping lines rather than slowing the server |

---

## Incorporating this into your project

For a production service, a mature server or library (nginx or Envoy in front, or Boost.Beast, Drogon or cpp-httplib inside your program) is the better choice. This project is most useful as a reference, and several pieces are small and self-contained enough to adapt:

- **`include/http/request_parser.hpp`, `src/request_parser.cpp`** - an incremental HTTP/1.1 parser with limits and strict chunked decoding
- **`include/http/poller.hpp`, `src/poller_kqueue.cpp`, `src/poller_epoll.cpp`** - one interface over kqueue and epoll
- **`include/http/task.hpp`** - a minimal lazy coroutine task with symmetric transfer
- **`include/http/thread_pool.hpp`** - a bounded thread pool with cooperative shutdown and a saturation check
- **`include/http/conditional.hpp`, `include/http/http_date.hpp`** - RFC 9110 preconditions, entity tags and HTTP dates, usable by any handler
- **`src/static_files.cpp`** - document-root containment that checks path elements, not strings

The library builds as a static library, `http_core`, that the server and tests link against.

---

## Building and testing

Every check runs locally through CMake presets. A workflow preset configures, builds and runs the tests in one command:

```sh
cmake --workflow --preset debug     # Debug build + tests
cmake --workflow --preset release   # Release build + tests
cmake --workflow --preset asan      # AddressSanitizer + UndefinedBehaviorSanitizer
cmake --workflow --preset tsan      # ThreadSanitizer
cmake --workflow --preset tidy      # Build with clang-tidy (warnings are errors)
```

Formatting:

```sh
cmake --build --preset debug --target format        # reformat in place
cmake --build --preset debug --target format-check  # fail on unformatted code
```

Each preset builds into `build/<preset>/`. The server binary is `build/<preset>/app/cpp_http_server`.

There are 241 unit, integration and stress tests. The server and stress tests run against both I/O models, under ASan, UBSan and TSan, on macOS (Clang) and Linux (GCC). The build has no warnings with `-Wall -Wextra -Wpedantic -Wconversion -Wshadow` and more, as errors. The tests cover:

- the parser, including split reads, limits, chunked framing and every refusal
- routing, middleware, CORS and `Server-Timing`
- dates, entity tags and conditional requests
- compression, checked with zlib's own decoder
- static files, listings and path containment
- both I/O models end to end: keep-alive, pipelining, timeouts, slow readers, load shedding and shutdown
- TLS: loading errors, TLS 1.2 and 1.3, ALPN, large bodies, close_notify, plain HTTP to the TLS port, stalled handshakes
- stress: hostile clients chosen at random, and stopping under load

### Fuzzing

Needs LLVM Clang (see the requirements above):

```sh
cmake --workflow --preset fuzz                     # each fuzzer for 60 s
cmake --preset fuzz -DHTTP_FUZZ_SECONDS=600        # longer runs
build/fuzz/fuzz/request_parser_fuzz -help=1        # or run one by hand
```

Five fuzzers cover the code that reads untrusted input, each checking properties rather than just "doesn't crash":

- `request_parser`: arbitrary bytes, parsed in one piece and in random chunks, must give the same requests and errors. Requests that do get through must respect the limits, and no request may carry `Transfer-Encoding` or mismatched `Content-Length` values (request smuggling). Each decoded body, re-encoded with the server's chunk encoder, must parse back to the same bytes.
- `url`: percent-encoding round-trips, and query decoding agrees with path decoding.
- `static_files`: no path, however strange, serves a file outside the root or a hidden file, or lists one in a directory listing.
- `conditional`: dates and entity tags that parse format back to themselves, and no garbled `If-*` header produces a `304` or passes a precondition.
- `compression`: any bytes, gzipped whole or streamed in fuzzer-chosen pieces, decode back exactly with zlib's own decoder, and each flushed piece decodes as soon as it arrives. `Accept-Encoding` gives the same answer whatever the order of its elements.

Inputs that once failed are kept in `fuzz/corpus/` with the seeds, and every other preset replays that corpus as ordinary tests, with any compiler. What the fuzzers and the stress tests found is in [docs/hardening.md](docs/hardening.md).

### Linux

Linux (GCC, epoll backend) is checked in Docker:

```sh
scripts/linux-test.sh                # debug and asan presets
scripts/linux-test.sh tsan release   # any presets
```

There is no hosted CI, by design: every check is one documented local command. Portfolio projects are updated rarely, and CI that nobody maintains tends to rot.

### Benchmarks

```sh
scripts/bench.sh                 # both I/O models, median of 3 runs
TLS=1 scripts/bench.sh           # the same scenarios over HTTPS
scripts/scaling.sh               # event loops: throughput by loop count
```

The results, with the conditions they were measured under and what they don't show, are in [docs/benchmarks.md](docs/benchmarks.md).

---

## Project structure

```
include/http/   public headers
src/            library implementation (http_core)
app/            server executable: options, signal handling, example routes
tests/          Catch2 unit, integration and stress tests
fuzz/           libFuzzer targets, seed corpora and a dictionary
www/            sample static site served by the app
scripts/        benchmark scripts, Linux check (Docker), dev certificate
cmake/          build helpers (warnings, sanitizers, clang-tidy, formatting)
docs/           plan, benchmarks and design notes
```

### Design notes

| Note | Covers |
|---|---|
| [implementation_plan.md](docs/implementation_plan.md) | goals, non-goals, phases, milestones and git workflow |
| [multi_reactor.md](docs/multi_reactor.md) | one event loop per core: the options, the choice, the measurements |
| [hardening.md](docs/hardening.md) | fuzzing and stress tests, and what they found |
| [benchmarks.md](docs/benchmarks.md) | throughput and latency at each milestone, and bugs found by measuring |
| [chunked_encoding.md](docs/chunked_encoding.md) | chunked requests and streamed responses, and request smuggling |
| [conditional_requests.md](docs/conditional_requests.md) | ETags, dates and RFC 9110's evaluation order |
| [middleware.md](docs/middleware.md) | the middleware chain, CORS and `Server-Timing` |
| [compression.md](docs/compression.md) | gzip, `Vary` and weak ETags |
| [directory_listings.md](docs/directory_listings.md) | listings and escaping untrusted names |
| [tls.md](docs/tls.md) | HTTPS through OpenSSL on both I/O models |

---

## Tech stack

| | |
|---|---|
| Language | C++20 |
| Build | CMake 3.25+ (presets and workflow presets), Ninja |
| Compilers | Apple Clang, LLVM Clang, GCC 13+ |
| Platforms | macOS (kqueue), Linux (epoll) |
| TLS | OpenSSL 3.0+ (tested with 3.0 and 4.x) |
| Compression | zlib |
| Tests | Catch2 v3, fetched at configure time |
| Analysis | ASan, UBSan, TSan, libFuzzer, clang-tidy, clang-format |
| Benchmarks | ApacheBench, scripted |

---

## About

Roy Watson has spent more than 30 years building systems where reliability is not optional. He programmed the propellant management system for NASA's Delta launch vehicles, built radiation detection software for Los Alamos and Sandia National Laboratories, and developed embedded vision systems for IBM's autonomous vehicle research. That background shapes how he approaches code that changes real systems: assume things will fail, decide deliberately what happens when they do, and test until the behaviour is pinned down.

He works across the stack, from back-end services and networking code like this to the mobile apps that talk to them, and when performance work requires dropping into C/C++, SIMD intrinsics, or custom memory management, he does not hand it off. Recent clients include the New York Public Library, Auddia, Bechtel, and Goodyear, and his own published apps have accumulated more than 275,000 downloads across Android and iOS.

He studied Physics and Mathematics at Purdue University and is a member of Mensa International.

This project is part of a series of public examples. Most of the series covers Android and Compose Multiplatform, beginning with [Android Custom Theme](https://github.com/roywatson/android_custom_theme) and [Compose Multiplatform Custom Theme](https://github.com/roywatson/cmp_custom_theme), and including [Android BLE Tools](https://github.com/roywatson/android_ble_tools). [Docker Cleaner](https://github.com/roywatson/docker_cleaner) moves to developer tooling in Go. This one goes down to the socket level: an HTTP server in modern C++, with two concurrency models, TLS, and the testing it takes to trust them.

Questions, corrections, or suggestions are welcome. Reach out through [roywatson.dev](https://www.roywatson.dev) or directly at rwatson@roywatson.com.

Available for contract and full-time engagements - [roywatson.dev](https://www.roywatson.dev)

[roywatson.dev](https://www.roywatson.dev) | [linkedin.com/in/roywatson3](https://linkedin.com/in/roywatson3) | [github.com/roywatson](https://github.com/roywatson)

This project is released under the [MIT License](LICENSE).
