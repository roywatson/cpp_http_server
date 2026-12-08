# C++20 HTTP Server — Implementation Plan

## Goals

A small HTTP/1.1 server written in modern C++20, with no third-party runtime
dependencies. It targets POSIX (macOS first, Linux second) and builds with
CMake.

The project is meant to grow into a **portfolio piece**. The aim isn't feature
count. It's code that a reviewer can read in an afternoon and come away
convinced the author understands three areas well.

### 1. Idiomatic modern C++

- **RAII everywhere.** No raw `new`/`delete`, and no manual `close()` outside
  a destructor. Ownership is explicit: move-only resource types, with
  `std::unique_ptr` only where ownership really needs to be on the heap.
- **Value semantics and clear interfaces.** Use `std::string_view` and
  `std::span` for non-owning views, `const`-correctness, `[[nodiscard]]`, and
  `noexcept` where it's true.
- **C++20 features used on purpose,** not for show: concepts to constrain
  handlers, `std::jthread`/`std::stop_token`, `std::format`, `std::chrono`,
  designated initializers, and coroutines in a later phase.
- **A deliberate error-handling policy.** Expected failures (bad input, timeouts)
  return result types. Exceptions are reserved for exceptional cases. The
  policy is written down and applied consistently.
- **Zero warnings** under `-Wall -Wextra -Wpedantic -Werror`, clean
  `clang-tidy`, and `clang-format` enforced.

### 2. Networking

- Direct use of the BSD sockets API, with no networking library hiding it:
  non-blocking sockets, partial reads and writes, `SIGPIPE`, and
  `SO_REUSEADDR`.
- A correct, **incremental HTTP/1.1 parser** that is safe against malformed
  and hostile input (size limits, slowloris-style timeouts) and backed by
  tests and fuzzing.
- A progression of I/O models from **blocking with a thread pool**, to an
  **event loop** (`kqueue` on macOS, `epoll` on Linux) behind one abstraction,
  to **C++20 coroutines** on top of the event loop.

### 3. Concurrency

- A hand-written **thread pool** with clean, cooperative shutdown via
  `std::stop_token`.
- Synchronization that is easy to reason about: shared mutable state is kept
  to a minimum, and wherever it exists it is documented and protected.
- Proven correct with **ThreadSanitizer** and stress tests, not just "it
  seems to work".
- A **multi-reactor** design (one event loop per core) as the final step,
  with benchmarks comparing it to the earlier models.

### Showcase qualities

- **Measurable.** Reproducible benchmarks (`wrk`) for each I/O model, with
  results and analysis in `docs/benchmarks.md`.
- **Explained.** A README with an architecture diagram, and short design notes
  (`docs/design/`) recording the major decisions and their trade-offs.
- **Verified.** Tests, sanitizer builds and `clang-tidy` all run locally
  through CMake presets, and the README documents the exact commands. There is
  no CI, by design: portfolio projects are updated rarely, and CI that nobody
  maintains rots.
- **Approachable.** A small codebase, consistent naming, and a public API that
  reads well in a short example:
  `router.get("/users/{id}", handler); server.run();`.

### Non-goals (for now)

- TLS/HTTPS. It could come later via OpenSSL as a stretch feature, but it
  isn't core.
- HTTP/2 or HTTP/3
- Windows support
- Full RFC 9112 compliance. The server handles the common cases correctly and
  rejects the rest cleanly.
- Matching the feature set of nginx or Boost.Beast. Depth and clarity matter
  more than breadth.

## Proposed Features

### Core (MVP)

1. **TCP listener**: binds to a configurable host and port, sets `SO_REUSEADDR`,
   and wraps sockets in RAII types.
2. **HTTP/1.1 request parsing**: request line, headers (case-insensitive),
   `Content-Length` bodies, and URL decoding of the path and query string.
3. **Response building**: status line, headers, body, and an automatic
   `Content-Length` and `Date`.
4. **Routing**: register handlers by method and path, for example
   `router.get("/hello", handler)`, with simple path parameters
   (`/users/{id}`).
5. **Static file serving**: serves files from a document root with MIME types
   chosen by extension, `index.html` as the default file, and protection
   against path traversal.
6. **Concurrency**: a fixed-size thread pool handles accepted connections.
7. **Keep-alive**: persistent connections with an idle timeout.
8. **Error handling**: well-formed `400`, `404`, `405`, `413`, `500` and `505`
   responses. A single bad request never brings down the server.
9. **Request limits**: maximum header size, maximum body size and a read
   timeout.
10. **Logging**: one access log line per request (method, path, status, bytes,
    duration).
11. **Graceful shutdown**: on `SIGINT`/`SIGTERM` the server stops accepting
    connections, finishes in-flight requests and exits.
12. **Configuration**: command-line flags for `--port`, `--host`, `--root` and
    `--threads`.

### Advanced (core to the portfolio story)

- Event-driven I/O (`kqueue`/`epoll`) behind a single `Poller` interface
- C++20 coroutines for the connection loop (`co_await socket.read(...)`)
- A multi-reactor setup with one event loop per core
- Benchmarks comparing the I/O models

### Stretch

- `Transfer-Encoding: chunked` (request and response)
- Middleware chain (logging, CORS headers, timing)
- `HEAD`, plus conditional GETs (`If-Modified-Since` / `ETag`)
- Directory listings
- gzip compression (would need zlib)
- TLS via OpenSSL

## Architecture

```
main.cpp ─► Server ─► Listener (accept loop)
                │
                └─► ThreadPool ─► Connection
                                     ├─ RequestParser ─► Request
                                     ├─ Router ─► Handler(Request) ─► Response
                                     └─ ResponseWriter
```

| Component        | Responsibility                                           |
|------------------|----------------------------------------------------------|
| `Socket`         | RAII file-descriptor wrapper, move-only                  |
| `Listener`       | `socket`/`bind`/`listen`/`accept`                        |
| `ThreadPool`     | Worker threads plus a task queue (`std::jthread`, `std::stop_token`) |
| `Connection`     | Read, parse, dispatch and write loop; keep-alive; timeouts |
| `RequestParser`  | Incremental parser over a byte buffer (`std::string_view`) |
| `Request`/`Response` | Plain value types, plus a `Headers` map              |
| `Router`         | Matches method and path to a handler; extracts path parameters |
| `StaticFiles`    | Handler that maps URL paths to files under the root      |
| `Logger`         | Thread-safe logging built on `std::format`               |

### Proposed layout

```
CMakeLists.txt
docs/implementation_plan.md
include/http/   socket.hpp listener.hpp thread_pool.hpp request.hpp
                response.hpp parser.hpp router.hpp static_files.hpp
                server.hpp logger.hpp mime.hpp
src/            matching .cpp files
app/main.cpp    CLI entry point and example routes
tests/          unit tests (parser, router, path sanitizing)
www/            sample static content
```

The code builds as a static library (`http_core`), with the executable and
tests linked against it.

### C++20 features to use

`std::jthread`/`std::stop_token`, `std::span`, `std::string_view`,
`std::format`, concepts (to constrain handler types), designated initializers
for config, `std::chrono` for timeouts, and `[[nodiscard]]`. Error paths that
are expected (parse failures, for example) return `std::expected`-style
results. If `<expected>` isn't available, use a small `Result<T>` type.

## Implementation Phases

Each phase ends with something that builds and can be run or tested.

| # | Phase | Deliverable | Done when |
|---|-------|-------------|-----------|
| 1 | **Project skeleton** | CMake library, executable and test targets; warnings as errors; sanitizer build option; test framework fetched with `FetchContent` (Catch2 or GoogleTest); `.clang-format` and `.clang-tidy`; CMake presets (debug, release, asan, tsan); git repo with `main` and `devel` branches | `ctest` runs one passing test under each preset |
| 2 | **Sockets and echo** | `Socket` and `Listener`, single-threaded accept loop that returns a fixed response | `curl localhost:8080` gets `200 OK` |
| 3 | **Request parser** | Incremental parser, `Request` type, limits, unit tests for valid and malformed input | Parser tests pass, including fuzz-style edge cases |
| 4 | **Response and router** | `Response` serializer, `Router` with path parameters, `404`/`405` handling | Example routes work through `curl` |
| 5 | **Concurrency** | `ThreadPool`, keep-alive loop, idle and read timeouts | Load test with `wrk` or `ab` runs without errors or leaks under ASan/TSan |
| 6 | **Static files** | MIME table, path sanitizing, `index.html` default | Serves `www/`; `../` traversal attempts get `403`/`404` |
| 7 | **Operational polish** | CLI flags, access log, graceful shutdown on signals; first benchmark baseline; README | Ctrl-C drains connections and exits cleanly; baseline recorded in `docs/benchmarks.md` |
| 8 | **Event loop** | `Poller` abstraction over `kqueue`/`epoll`, non-blocking sockets, a connection state machine | Same integration tests pass on both backends; benchmark compared with phase 7 |
| 9 | **Coroutines** | Awaitable socket operations on the event loop; connection logic rewritten as a coroutine | The connection code reads top to bottom; tests and TSan are clean |
| 10 | **Multi-reactor** | One event loop per core, with the work of accepting connections spread across loops | Scaling benchmark across core counts; design note written |
| 11 | **Hardening** | Fuzz the parser with libFuzzer; add stress tests | A fuzzing run of fixed length finds no crashes |
| 12 | **Stretch features** | Pick from the Stretch list | Covered by the phase's own tests |

## Milestones

Each milestone is a state of the project that is complete enough to present.
`devel` is merged to `main` when a milestone is finished.

| Milestone | Phases | Result |
|-----------|--------|--------|
| **M1: Basic server** | 1–4 | Single-threaded server with a parser, router and tests |
| **M2: Concurrent server** | 5–7 | Thread pool, static files, clean shutdown, README and baseline benchmarks. A complete portfolio piece on its own |
| **M3: Event-driven** | 8–9 | `kqueue`/`epoll` event loop and coroutine-based connections |
| **M4: Scalable and hardened** | 10–11 | One event loop per core, fuzzing, final benchmarks and design notes |
| **M5+: Extras** | 12 | Stretch features, one milestone each as needed |

## Git Workflow

- **`main`** holds finished milestones only. It is updated only by merging
  `devel` when a milestone is complete, and each such merge is tagged
  (`v0.1.0` for M1, `v0.2.0` for M2, and so on).
- **`devel`** is the integration branch. It should always build and pass its
  tests.
- **`feature/*`** branches come off `devel`, one per feature or phase step,
  for example `feature/request-parser` or `feature/thread-pool`. Each is
  merged back to `devel` when complete.
- **`fix/*`** branches come off `devel` for bug fixes, for example
  `fix/partial-write`. Each is merged back to `devel` when complete.
- A branch is merged only when the build has no warnings, the tests pass, and
  the sanitizer presets are clean.

## Testing Strategy

- **Unit tests**: parser (including split reads, bad request lines, oversized
  headers), router matching, URL decoding and path sanitizing.
- **Integration tests**: start the server on an ephemeral port in-process,
  send raw requests over a socket and assert on the responses.
- **Manual and load checks**: `curl -v`, `wrk` or `ab`, and builds with
  `-fsanitize=address,undefined` and, separately, `-fsanitize=thread`.

## Risks and Decisions

- **Thread pool, then event loop, then coroutines**: the server moves through
  these I/O models on purpose, and that progression is part of the portfolio
  story. To make it possible, the parser and router must not depend on how
  I/O is done: they operate on bytes and `Request`/`Response` values only.
  Then each I/O model replaces only the `Connection` layer, and the benchmarks
  compare like with like.
- **Scope creep**: phases 1–7 are a complete, presentable project on their
  own. Finish and polish them before moving on to phases 8 and later.
- **Partial reads and writes**: the parser is incremental from day one, and
  writes loop until every byte is sent. This is the most common source of
  bugs in hand-rolled servers.
- **`SIGPIPE`**: ignore it at startup (or use `SO_NOSIGPIPE` on macOS) so a
  client that disconnects can't kill the process.
- **`std::format` availability**: Apple Clang supports it in recent versions.
  If it doesn't, fall back to `{fmt}`.
