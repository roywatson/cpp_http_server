# Hardening: fuzzing and stress tests

Phase 11 added two kinds of adversarial testing: libFuzzer targets for the
code that parses untrusted input, and stress tests that run hostile clients
against the whole server. This note records what they check, what they
found, and how to run them.

## Fuzzing

Five targets, in `fuzz/`, each checking properties rather than just
"doesn't crash" (all are built with ASan and UBSan, and with the
standard library's own precondition checks on):

| Target | Input | Checks |
|---|---|---|
| `request_parser` | A byte stream: one or more pipelined requests. The first byte seeds the chunk sizes | The same requests and errors whether the stream is parsed in one piece or in random chunks (as small as one byte). Every request that gets through respects the limits, has a body exactly as long as its `Content-Length`, and carries no `Transfer-Encoding` (no request smuggling). Since phase 12, chunked bodies are decoded too, and each decoded body, re-encoded with the server's chunk encoder, must parse back to the same bytes |
| `url` | Any string | Percent-encoding uses only unreserved characters, `/` and `%XX`, and decoding undoes it exactly. Decoding as a query equals decoding as a path with raw `+` turned into spaces. `parse_query()` fails exactly when an escape is invalid |
| `static_files` | A path, any bytes | Against a scratch site with a file outside the root, a hidden file, and symlinks leading out: no response ever contains those files' contents (a random token, so an input can't fake it). Since phase 12, listings are on, and a listed directory holds a hidden file and symlinks leading out whose names contain the token, so listing them fails too |
| `conditional` (phase 12) | One `If-*` header, chosen by the first byte, with any value | A date that parses formats as an IMF-fixdate that parses back to the same time; likewise an entity tag. No value produces a 304 or passes `If-Match` unless it lists the current tag or `*`, and no date header has an effect unless its date is valid |
| `compression` (phase 12) | Any bytes, split into pieces by length bytes; the first byte also picks the level | The pieces, gzipped as a streamed body is (a sync flush after each), decode back exactly with zlib's own decoder: in full, and after each of the first eight pieces, up to that piece. `gzip()` on the whole input round-trips too. As an `Accept-Encoding` value, the input gets the same answer with its elements reversed |

The parser target uses small limits (256-byte request line, 512 bytes of
headers, 8 headers, 1 KiB body) so short inputs reach every limit check. A
dictionary (`fuzz/http.dict`) gives the fuzzer HTTP's tokens.

### Results

After the fixes below, each target ran for 5 minutes
(release-level optimization with ASan and UBSan, Homebrew Clang 23, on a
machine shared with other fuzzing work):

| Target | Executions | Per second | Coverage (edges) | Corpus |
|---|--:|--:|--:|--:|
| `request_parser` | 6.8 million | 22,500 | 513 | 314 inputs |
| `url` | 9.8 million | 32,700 | 193 | 236 inputs |
| `static_files` | 13.1 million | 43,400 | 611 | 78 inputs |
| `conditional` (phase 12) | 33.3 million | 110,700 | 660 | 304 inputs |
| `request_parser` with chunked bodies (phase 12, after the fix) | 9.2 million | 30,700 | 802 | 481 inputs |
| `static_files` with listings (phase 12) | 16.4 million | 54,300 | 824 | 99 inputs |
| `compression` (phase 12) | 2.5 million | 8,200 | 282 | 289 inputs |

No failures. The `fuzz` workflow preset repeats this for 60 seconds per
target.

### What it found

Both findings came within the first seconds of the first run.

- **A NUL byte cut file names short.** `StaticFiles` passed path segments
  to the file system unchecked, and the OS reads a name only up to its
  first NUL. So `index.html\0.txt` served `index.html`, and `\0anything`
  was treated as the root directory. Nothing outside the root was
  reachable, because the `..` and symlink checks run on the whole path, and
  over HTTP the request parser already refused `%00` with 400. But
  `StaticFiles` is a public handler that other code can call, so it now
  answers 404 for any segment containing NUL. A unit test covers it.
- **A check of mine was wrong, not the parser.** I first asserted at most
  one `Content-Length` per request. The fuzzer produced two identical ones,
  which the parser accepts deliberately: RFC 9112 allows repeated
  `Content-Length` fields that agree. The check became stronger and
  correct: the body is exactly as long as the (agreed) length.

The first fuzzer also reported the redirect body echoing a path containing
the word the oracle looked for. That was the oracle's fault, so the secret
files now hold a random token.

In phase 12, the parser fuzzer found an inconsistency in the new chunked
decoding within its first minute. A trailer line that was too long and
ended in a bare LF got 400 when the whole line had arrived, because the
line ending was checked before the size, but 431 when it arrived in pieces,
because the size limit tripped on the partial line first. Either answer
refuses the request, but the server's answer shouldn't depend on how the
bytes were split, so the size limits are now checked first in both cases.

Every input that failed is kept in `fuzz/corpus/<target>/`, next to the
hand-written seeds.

### Replaying the corpus in every build

libFuzzer needs LLVM's Clang, which neither Apple's Clang nor GCC provides.
So every other preset builds each target with a small driver
(`fuzz/replay_main.cpp`) that runs it over `fuzz/corpus/<target>/` as an
ordinary test, with any compiler and under every sanitizer. Inputs that
once found a bug stay fixed everywhere, including on Linux with GCC.

## Stress tests

`tests/stress_test.cpp` runs eight client threads against each I/O model,
each repeatedly picking at random (from a fixed seed) one of:

- a keep-alive session of 1 to 5 requests;
- 2 to 10 pipelined requests in one write, some with bodies up to 20 KB;
- a request written 1 to 16 bytes at a time;
- random bytes that can't be a request;
- part of a request, then a close, sometimes with a reset (`SO_LINGER` 0);
- a connection that sends nothing.

Every valid request must get the right answer (status and echoed body),
garbage must get an error status or a close, and afterwards the server must
answer a new request within a second. A second test stops the server while
the clients keep it busy: `run()` must return within 3 seconds, and every
response that does arrive must still be right. Under TSan the same tests
look for data races.

### What they found

- **Connections attempted after `stop()` hung.** `run()` returned with the
  listening socket still open, until the `Server` itself was destroyed. A
  client connecting after the stop completed the TCP handshake in the
  kernel's backlog and then waited for an accept that never came: 5 seconds,
  the test client's timeout. `run()` now closes the listener once it stops
  accepting (once every event loop has finished, since they share it), so
  late clients are refused or reset at once. A regression test checks that
  connecting after `run()` returns fails.
- **The thread pool closes idle keep-alive connections under load, and a
  client must retry.** When every worker is busy, the thread pool gives up
  a keep-alive connection that has been idle for 50 ms (phase 7). Under
  GCC's ASan, a pipelining client's next request could take longer than
  that to arrive, and the server closed the connection while the request
  was on its way. That is the keep-alive race HTTP leaves to clients: RFC
  9112 (section 9.3.2) expects them to retry requests a closed connection
  left unanswered. The test clients now do, as browsers do, up to four
  attempts; a request that is never answered, or answered wrongly, still
  fails the test.

The stress clients run for at most 1.5 seconds or 250 iterations each,
whichever comes first, so slow sanitizer builds do less work rather than
time out.

Later (phase 12), running all four presets back to back on macOS made
dozens of unrelated tests fail with "connect: Can't assign requested
address". The cause was the stop-under-load test: its clients reconnected
as fast as they could until the server stopped, about 18,000 connections
in a second. The side that closes a TCP connection first keeps it in
TIME_WAIT for 30 seconds on macOS, and here that was the clients, so each
connection held one of the roughly 16,000 ephemeral ports. Two test runs
within 30 seconds ran out. A 1 ms pause between the clients' connections
keeps the server just as busy while stopping. A whole test run now leaves
about 9,000 sockets in TIME_WAIT instead of 24,000.

Also in phase 12, the hostile-clients test failed in 3 of 75 runs under
TSan on Linux: the thread pool answered a valid request with `503 Service
Unavailable`, because its queue was full. That is its intended answer when
saturated, and TSan makes everything several times slower. The same 75
runs of the previous release didn't fail. The chunked code isn't reached by
that test's traffic, though, and that difference alone isn't conclusive. As
with a closed keep-alive connection, a real client would retry, so the
stress clients now retry a 503 that carries `Retry-After` and
`Connection: close`, within the same four attempts, and the test reports
how many requests needed it. Any other 503 still fails. In 50 runs since,
none failed, and 8 requests in all were retried after a 503.

## Running

```sh
cmake --workflow --preset fuzz                 # each fuzzer for 60 s
cmake --preset fuzz -DHTTP_FUZZ_SECONDS=600    # then: ctest --preset fuzz
build/fuzz/fuzz/static_files_fuzz -help=1      # run one by hand
./build/debug/tests/http_tests "[stress]"      # the stress tests alone
```

New interesting inputs go to `build/fuzz/fuzz/corpus/<target>/`, failing
ones to `build/fuzz/fuzz/artifacts/`. To keep a failing input as a
regression test, copy it into `fuzz/corpus/<target>/`.
