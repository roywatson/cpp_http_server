# Benchmarks

Throughput and latency of `cpp_http_server`, recorded at milestones so each
I/O model can be compared with the one before it. The numbers come from
`scripts/bench.sh`. They are a baseline for comparing versions on one machine,
not a capacity figure: the load generator runs on the same machine as the
server, and ApacheBench is single-threaded.

## Running

```sh
cmake --workflow --preset release
scripts/bench.sh                 # both I/O models, median of 3 runs
scripts/bench.sh release 5       # median of 5 runs
scripts/bench.sh release 3 events   # one model only
THREADS=16 LOOPS=4 scripts/bench.sh   # other settings: see the script's header
TLS=1 scripts/bench.sh           # the same scenarios over HTTPS
scripts/scaling.sh               # event loops: throughput by loop count
```

The script starts the server on a free port, runs each scenario with `ab`
against each I/O model, and prints the tables below. The thread pool gets a
fixed number of workers (64 by default), and the event-loop model a fixed
number of loops (`LOOPS`, 1 by default), so results don't depend on the
machine's core count.

`scripts/scaling.sh` measures the event-loop model at several loop counts.
It runs several `ab` processes at once, because one can't drive more than
about 100k requests/s, and rotates through the loop counts so that changes
in machine load affect them all alike. The script waits for `TIME_WAIT`
sockets to drain between runs: on macOS a closed connection holds a port for
about 30 seconds, and there are only about 16k ephemeral ports.

Bursts of new connections are limited by the kernel's listen backlog, which
macOS caps at `kern.ipc.somaxconn` (128 by default). If the server can't
accept them fast enough, the kernel resets the rest, and `ab` aborts on the
first reset. Release builds keep up with the scenarios here; slower builds
(ASan, TSan) may not at 500 or more clients. Raising the cap
(`sudo sysctl kern.ipc.somaxconn=1024`) avoids this.

## Phase 7: thread pool, one connection per worker (M2)

### Baseline: cpp_http_server 0.2.0, release build

- Machine: Apple M5 Pro, 18 cores, Darwin 27.0.0
- Compiler: Apple clang version 21.0.0 (clang-2100.4.1.1)
- Client: ApacheBench 2.3 on the same machine, median of 3 runs
- Server: 64 worker threads

#### Access log off

| Scenario | Clients | Requests | Requests/s | Kept alive | p50 (ms) | p99 (ms) | Max (ms) | Errors |
|---|--:|--:|--:|--:|--:|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 50000 | 235837.93 | 99% | 0 | 0 | 1 | 0 |
| Static file, keep-alive | 50 | 50000 | 63817.76 | 99% | 0 | 8 | 52 | 0 |
| Dynamic route, new connection per request | 50 | 5000 | 42445.54 | 0% | 1 | 1 | 1 | 0 |
| Overload: more clients than workers, keep-alive | 200 | 5000 | 38395.38 | 0% | 5 | 11 | 13 | 0 |

#### Access log on (written to a file)

| Scenario | Clients | Requests | Requests/s | Kept alive | p50 (ms) | p99 (ms) | Max (ms) | Errors |
|---|--:|--:|--:|--:|--:|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 50000 | 178510.86 | 99% | 0 | 1 | 2 | 0 |

### What the numbers say

- **Keep-alive is what makes this design fast.** Once a connection is set up,
  a dynamic route costs a few microseconds, and p99 latency stays under 1 ms.
  With 50 clients on one machine, `ab` is probably as much the limit here as
  the server.
- **Static files cost about 3.7 times as much as a dynamic route.** Every
  request resolves its path with `std::filesystem::canonical` (a `realpath()`
  that checks each path component), then makes `stat`, `open` and `read`
  calls. There is no file cache. This is the clearest target if static file
  speed matters.
- **A new connection per request costs about 5 times as much as reusing one.**
  The TCP handshake, the lingering close and the extra wake-ups dominate.
- **The access log costs about 25%.** Lines are formatted on the worker
  threads and written in batches by the logger's own thread, so workers never
  wait for I/O. Most of the remaining cost is formatting.
- **Overload is handled by shedding keep-alive.** With 200 clients and 64
  workers, every response says `Connection: close`, so connections take turns
  on the workers instead of 136 clients waiting for an idle keep-alive client
  to time out. There are no errors and p99 latency is 11 ms. Throughput falls
  to roughly the new-connection-per-request rate, because that is what every
  request becomes.

The last point is the limit of this design. A blocking worker can serve only
one connection at a time, so open connections beyond the thread count must
either wait or be closed. Phase 8 replaces the model with an event loop, where
an idle connection costs a few hundred bytes rather than a thread.

### A load-shedding fix found while benchmarking

Shedding first triggered whenever the thread pool's queue was non-empty. The
benchmark showed that with 64 workers and only 50 clients, just 53% of
requests kept their connection. Each close made a client reconnect, and its
new connection waited in the queue for a few microseconds before an idle
worker took it. Other workers answering at that moment saw a non-empty queue
and closed their connections too, which caused more reconnects.

Shedding now triggers only when the pool is saturated, meaning there are more
tasks (queued or running) than workers (`ThreadPool::saturated()`). Measured
the same way (static file, 64 workers, 50 clients, 20,000 requests),
connection reuse rose from 53% to 99%, and throughput rose from about 52k to
about 62k requests per second.

## Phase 8: event loop (`--io events`)

Phase 8 added a single-threaded kqueue/epoll event loop next to the thread
pool. Both models are measured in the same run, so they can be compared with
each other.

The machine was busy during this run: other processes kept the load average
around 20 on 18 cores. Absolute numbers are therefore about half of the phase
7 baseline. To check that this was the machine and not the code, the v0.2.0
build and the current build were run in turn on the same `ab` scenario. Both
measured about 100k requests per second. A run on a quiet machine will
replace these numbers.

### cpp_http_server 0.2.0 (phase 8), release build

- Machine: Apple M5 Pro, 18 cores, Darwin 27.0.0
- Compiler: Apple clang version 21.0.0 (clang-2100.4.1.1)
- Client: ApacheBench 2.3 on the same machine, median of 3 runs
- Thread pool: 64 worker threads; event loop: 1 thread

#### Thread pool (--io threads)

##### Access log off

| Scenario | Clients | Requests | Requests/s | Kept alive | p50 (ms) | p99 (ms) | Max (ms) | Non-2xx | Errors |
|---|--:|--:|--:|--:|--:|--:|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 50000 | 105243.44 | 99% | 0 | 1 | 3 | 0 | 0 |
| Static file, keep-alive | 50 | 50000 | 55155.56 | 99% | 0 | 8 | 58 | 0 | 0 |
| Dynamic route, new connection per request | 50 | 5000 | 19757.22 | 0% | 3 | 3 | 4 | 0 | 0 |
| Many clients, keep-alive | 200 | 5000 | 22780.29 | 0% | 9 | 10 | 10 | 0 | 0 |
| Many clients, keep-alive | 1000 | 5000 | 19493.41 | 0% | 34 | 145 | 145 | 4760 | 0 |

##### Access log on (written to a file)

| Scenario | Clients | Requests | Requests/s | Kept alive | p50 (ms) | p99 (ms) | Max (ms) | Non-2xx | Errors |
|---|--:|--:|--:|--:|--:|--:|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 50000 | 100385.88 | 99% | 0 | 1 | 4 | 0 | 0 |

#### Event loop (--io events)

##### Access log off

| Scenario | Clients | Requests | Requests/s | Kept alive | p50 (ms) | p99 (ms) | Max (ms) | Non-2xx | Errors |
|---|--:|--:|--:|--:|--:|--:|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 50000 | 86282.91 | 99% | 1 | 1 | 3 | 0 | 0 |
| Static file, keep-alive | 50 | 50000 | 11420.15 | 99% | 4 | 9 | 15 | 0 | 0 |
| Dynamic route, new connection per request | 50 | 5000 | 21410.62 | 0% | 2 | 3 | 5 | 0 | 0 |
| Many clients, keep-alive | 200 | 5000 | 84707.00 | 100% | 2 | 7 | 8 | 0 | 0 |
| Many clients, keep-alive | 1000 | 5000 | 63005.62 | 100% | 8 | 37 | 38 | 0 | 0 |

##### Access log on (written to a file)

| Scenario | Clients | Requests | Requests/s | Kept alive | p50 (ms) | p99 (ms) | Max (ms) | Non-2xx | Errors |
|---|--:|--:|--:|--:|--:|--:|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 50000 | 70242.97 | 99% | 1 | 2 | 4 | 0 | 0 |

### What the numbers say

- **One event-loop thread nearly matches 64 workers when clients are few.**
  With 50 keep-alive clients the event loop serves about 86k requests per
  second on one core, against 105k for 64 threads.
- **With many clients, the event loop wins by about 4 times.** With 200 or
  1000 clients it keeps every connection alive and serves 63k to 85k
  requests per second without errors. The thread pool must shed keep-alive
  (0% kept alive), so every request pays for a new connection. At 1000
  clients, 95% of requests get a fast 503 because the queue is full. That is
  the right behaviour for the thread pool, but it is still the limit of
  that design.
- **Static files are the event loop's weak spot: about 5 times slower.** Every
  file request makes blocking file system calls (`realpath`, `stat`, `open`,
  `read`) on the only thread, so they are serialized. The thread pool runs
  them on 64 threads at once. Handing file I/O to a few helper threads, or
  caching small files, would fix this. Phase 10's loop per core helps too.
- **New connections cost the same in both models** (about 20k per second).
  The TCP handshake and close dominate, not the I/O model.
- **The access log costs the event loop about 20%** (86k down to 70k), because
  lines are formatted on the loop thread. The thread pool spreads that cost
  across its workers.

### Found while benchmarking

- **The listen backlog was too small.** The server asked for a backlog of
  128. Bursts of new connections overflowed it, and the kernel reset the
  extra connections. The default is now 4096, which the kernel caps to its
  own limit. The thread pool's accept thread also now takes up to 64
  connections per wake-up instead of one, because handling one connection at
  a time could not keep up while it was also rejecting others with 503.
- **Rejected connections were closed at once.** A 503 was sent, then the socket
  was closed with the client's request still unread, and that close can
  reset the connection. Rejected connections now get the same graceful close
  as served ones (FIN, then discard input until the client closes). In the
  thread pool this happens inside the accept thread's `poll()` loop, so it
  never blocks accepting.
- **A fixed benchmark port can collide with something else.** Another local
  service on the old port 8089 answered the script's readiness check, so the
  benchmark measured the wrong server. The script now starts the server on
  port 0 and reads the real port from its log.

## Phase 9: coroutine event loop

Phase 9 rewrote the event loop's per-connection state machine as one C++20
coroutine per connection. That rewrite shouldn't change throughput, so this
run compares the two event loops directly rather than repeating the full
table.

### Phase 8 (`devel`) against phase 9, release build, `--io events`

The machine was heavily loaded (load average 24 to 33, from other work),
so absolute numbers are low and noisy. To keep the comparison fair, the two
builds alternated: phase 8, phase 9, phase 8, phase 9, one run each
(`scripts/bench.sh release 1 events`). Requests per second, access log off:

| Scenario | Clients | Phase 8 (state machine) | Phase 9 (coroutines) |
|---|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 90.6k, 81.0k | 84.1k, 58.7k |
| Static file, keep-alive | 50 | 8.5k, 8.7k | 9.5k, 11.0k |
| Dynamic route, new connection per request | 50 | 16.0k, 20.4k | 22.0k, 22.4k |
| Many clients, keep-alive | 200 | 82.4k, 95.8k | 82.0k, 90.4k |
| Many clients, keep-alive | 1000 | 38.0k, 63.4k | 62.6k, 61.6k |

No errors and no non-2xx responses in any run. The differences go both ways
and are no larger than the differences between two runs of the same build,
so the coroutines cost nothing measurable here, even though each request
now allocates a few coroutine frames on the heap (one for each nested task
it awaits: reading the request, sending the response). To be repeated on a quiet machine with three
runs per scenario.

## Phase 10: one event loop per core

Phase 10 runs `ServerConfig::loops` event loops, one per core by default,
all accepting from one listening socket (see
[multi_reactor.md](multi_reactor.md)). Two runs, release
build, with other work keeping the load average between 20 and 25 on the
18-core machine, so absolute numbers are low and noisy.

### Scaling with the number of loops

`scripts/scaling.sh release 3`: four ab processes at once, keep-alive
requests to a dynamic route, median of 3 rotations.

| Loops | Requests/s, 50 clients | Speed-up | Requests/s, 400 clients | Speed-up | Errors |
|--:|--:|--:|--:|--:|--:|
| 1 | 85470 | 1.0x | 84069 | 1.0x | 0 |
| 2 | 121803 | 1.4x | 125471 | 1.5x | 0 |
| 4 | 128783 | 1.5x | 145243 | 1.7x | 0 |
| 8 | 123533 | 1.4x | 152091 | 1.8x | 0 |
| 18 | 117440 | 1.4x | 147167 | 1.8x | 0 |

Throughput levels off at about 150k requests/s from four loops on. Eight ab
processes instead of four gave the same ceiling (143k and 149k at 4 and 8
loops), so the clients aren't the limit: the CPU is, shared by server,
clients, loopback TCP and the other work on the machine. This shows the
loops scale until the CPU runs out, not where they would stop on a quiet
machine.

### Thread pool against 18 event loops

`LOOPS=18 scripts/bench.sh release 3`, access log off:

| Scenario | Clients | Thread pool (64 threads) | Event loops (18) | Event loop in phase 8 (1) |
|---|--:|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 98.5k/s | 104.8k/s | 86k/s |
| Static file, keep-alive | 50 | 59.1k/s | 50.9k/s | 11k/s |
| Dynamic route, new connection per request | 50 | 19.4k/s | 23.8k/s | 16k to 20k/s |
| Many clients, keep-alive | 200 | 22.3k/s | 100.0k/s | 85k/s |
| Many clients, keep-alive | 1000 | 19.4k/s (95% got 503) | 72.4k/s | 63k/s |

(The phase 8 column is from earlier runs under similar load, for scale
only.) No errors in any run. What changed:

- **Static files no longer bottleneck on one thread.** With one loop, the
  blocking file system calls for each file ran one at a time: 11k/s against
  the thread pool's 55k/s. With 18 loops they run in parallel, at 51k/s,
  close to the thread pool.
- **Single-ab scenarios are client-bound.** One ab process tops out near
  100k requests/s, so "Dynamic route, keep-alive" and "200 clients" can't
  show more than that for either model. scaling.sh, with four clients,
  reaches about 150k.
- **The many-clients gap remains.** The thread pool still sheds keep-alive
  beyond its worker count; the event loops keep every connection open.

## Phase 12: 1.0.0, with HTTPS

Measured on a quiet machine (load average 1.3 to 3), unlike phases 8
to 10. Release build, `LOOPS=18`, median of 3 runs. Runs made after other
work started on the machine (six fuzzers) were discarded.

### Plain HTTP

`LOOPS=18 scripts/bench.sh release 3`, access log off:

| Scenario | Clients | Thread pool (64 threads) | Event loops (18) |
|---|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 231k/s | 209k/s |
| Static file, keep-alive | 50 | 66.3k/s | 66.2k/s |
| Dynamic route, new connection per request | 50 | 37.2k/s | 25.7k/s |
| Many clients, keep-alive | 200 | 37.8k/s (0% kept alive) | 128k/s |
| Many clients, keep-alive | 1000 | 30.3k/s (83% got 503) | 92.1k/s |

With the access log on, the dynamic route served 193k/s (thread pool) and
216k/s (event loops). No errors in any run. On a quiet machine the
single-`ab` keep-alive scenarios reach 210k to 230k/s, about twice the
phase 8 to 10 figures, which were measured under a load average of 20 to 33.
The relationships between the models are the same as before: close with
few clients, and the event loops 3 to 4 times faster with many.

### What TLS costs plain HTTP

Every plain read and write now goes through `detail::Transport`, which
checks whether the connection has a TLS session. To measure that, the
0.9.0 build (before TLS) and the 1.0.0 build were benchmarked in turn,
0.9.0, 1.0.0, 0.9.0, 1.0.0, one run each:

| Scenario | Clients | 0.9.0 | 1.0.0 |
|---|--:|--:|--:|
| Dynamic route, keep-alive, thread pool | 50 | 214k, 212k | 210k, 211k |
| Dynamic route, keep-alive, event loops | 50 | 232k, 237k | 230k, 235k |
| Static file, keep-alive, thread pool | 50 | 68.4k, 68.4k | 62.9k, 65.4k |
| Static file, keep-alive, event loops | 50 | 67.9k, 67.3k | 63.6k, 66.2k |

The static-file gap looked larger than the rest, so both builds were served
side by side and measured alternately, ten runs each:

| Static file, keep-alive, 50 clients | 0.9.0 | 1.0.0 | Difference |
|---|--:|--:|--:|
| Thread pool | 67.1k/s | 66.4k/s | 1.0% |
| Event loops | 67.0k/s | 66.2k/s | 1.2% |

About 1%, in every pairing: real, but small, and about what the dynamic
route showed too. The other scenarios differed in both directions by no
more than repeated runs of one build do.

### HTTPS

`TLS=1 LOOPS=18 scripts/bench.sh release 3`: TLS 1.2 (macOS's `ab` is
built on LibreSSL, whose TLS 1.3 fails against OpenSSL 4; see
[tls.md](tls.md)), ECDSA P-256 certificate, access log off.

| Scenario | Clients | Thread pool (64 threads) | Event loops (18) |
|---|--:|--:|--:|
| Dynamic route, keep-alive | 50 | 61.0k/s | 60.4k/s |
| Static file, keep-alive | 50 | 44.1k/s | 46.6k/s |
| Dynamic route, new connection per request | 50 | 1,270/s | 1,262/s |
| Many clients, keep-alive | 200 | (see below) | 25.5k/s |
| Many clients, keep-alive | 1000 | (see below) | 6.5k/s |

No errors in the rows shown. **These numbers measure `ab`, not the
server.** The two models give the same figures, and one `ab` process does
all the client's encryption and every client handshake (in LibreSSL, on
one thread). Four `ab` processes at once against the event loops:

| Scenario | 1 `ab` | 4 `ab` | Scaling |
|---|--:|--:|--:|
| Dynamic route, keep-alive (50 clients each) | 57.2k/s | 127k/s | 2.2x |
| New connection per request (50 clients each) | 1,271/s | 4,029/s | 3.2x |

So the server handles at least 127k requests/s over kept-alive TLS
connections and at least 4,000 full handshakes per second. Each
handshake costs the server an ECDHE key exchange and an ECDSA signature.
A returning client could skip most of that by resuming its session, which
OpenSSL supports by default, but `ab` never resumes. Measuring the real ceiling needs a faster client, such as
wrk with OpenSSL, on another machine.

The many-clients rows with 200 and 1000 clients show handshakes again:
each `ab` client makes only 5 requests, so most of the time goes to the
first handshake on each connection.

### A load-shedding bug found while benchmarking

With four `ab` processes over TLS (200 clients, 64 workers), the thread
pool failed about 2.2% of requests: 1,736 of 80,000. They weren't 503s
(none were logged) but `ab`'s "Length" failures: requests sent on
connections the server had closed.

The thread pool sheds idle connections while others wait for a worker
(see phase 7). It counted a connection as idle when a short wait for
request bytes ended with none. A TLS connection in the middle of its
handshake has no request bytes yet either, so under load, handshakes
were abandoned halfway. That wasted the handshake, and the client's
request never got an answer. Plain HTTP doesn't hit this, because the
request follows the connection at once.

Now a connection whose handshake has begun but not finished
(`Transport::handshaking()`) isn't shed for load. It keeps its worker
until its request arrives or its idle deadline passes, like any slow
client. A stopping server still closes it. A test holds the only worker
with a half-sent ClientHello, queues a second connection, and checks the
first isn't closed: it failed before the fix. Measured again, the same
four `ab` processes had no failures, keep-alive or not. They also served
about 3,200 requests/s against about 1,800 before, but load on the
machine may have been rising by then, so that comparison is less certain
than the failures. The thread-pool rows for 200 and 1000 clients over
HTTPS were measured before the fix, so they aren't shown; by the time it
was fixed, the machine was no longer quiet.

