# Design note: one event loop per core

Phase 10 runs the event-loop model (`--io events`) on several threads: one
`detail::EventLoop` per thread, `ServerConfig::loops` of them, by default
one per core. This note records how connections are spread across the
loops, the alternatives, and what the measurements show.

## The shape

```
                 ┌────────────── listening socket ──────────────┐
                 │ (non-blocking; watched by every loop)        │
                 ▼                    ▼                         ▼
          ┌─────────────┐      ┌─────────────┐           ┌─────────────┐
 thread 0 │ EventLoop 0 │      │ EventLoop 1 │    ...    │ EventLoop N │
 (caller) │ Poller      │      │ Poller      │           │ Poller      │
          │ wake socket │      │ wake socket │           │ wake socket │
          │ connections │      │ connections │           │ connections │
          └─────────────┘      └─────────────┘           └─────────────┘
                 └──────────── shared: Router, ServerConfig, ───┘
                               open-connection count, stop flag
```

- Each loop is the single-threaded reactor from phases 8 and 9, unchanged
  inside: its own `Poller`, its own connections and deadlines, and one
  coroutine per connection. A connection stays on the loop that accepted
  it for its whole life, so no connection state is shared between threads
  and nothing in a loop needs a lock.
- What the loops share is small and read-mostly: the listening socket, the
  `Router` and `ServerConfig` (read-only), the stop flag, and one atomic
  count of open connections, so `max_connections` is a limit for the whole
  server rather than for each loop.
- `Server::run()` starts loops 1 to N−1 on `std::jthread`s and runs loop 0
  on the calling thread, so a server with one loop still uses no extra
  thread. If a loop throws, it stops the server; `run()` rethrows the first
  failure once every loop has finished.
- Each loop has its own wake-up socket pair. `Server::stop()` writes a byte
  to every one: still only `send()` calls on a vector built in the
  constructor, so it stays async-signal-safe. A single shared wake-up
  socket wouldn't work, because the first loop to drain it would leave the
  others asleep.

## How connections are spread: the options

| | Shared listener (chosen) | `SO_REUSEPORT`, a listener per loop | Acceptor thread |
|---|---|---|---|
| How | Every loop watches the same non-blocking listening socket and accepts from it | Each loop binds its own socket to the same port; the kernel picks a socket for each connection | One thread accepts and hands each socket to a loop in turn, through a queue and the loop's wake-up socket |
| Balance | Whoever gets to `accept()` first; a busy loop naturally takes less | Even on Linux (a hash of the connection's addresses), but blind to how busy each loop is | Even (round-robin), also blind to load |
| Wasted wake-ups | kqueue wakes every loop for each new connection, and the losers get `EAGAIN`; epoll's `EPOLLEXCLUSIVE` wakes one | None | None |
| Portability | Same everywhere | macOS accepts the option but doesn't spread connections: almost all go to one socket | Same everywhere |
| Cost | None beyond the wake-ups | One socket per loop; binding port 0 needs the first socket's port reused for the rest | An extra hop between threads for every connection, and one thread doing all the accepting |

The shared listener won because it is the only option that behaves the same
on both platforms this project targets, and it needs no new machinery: the
listener was already non-blocking with batched accepts (phase 8), and a
loop that loses the race simply sees `EAGAIN`, which it already handled.

On Linux, `Poller::add_shared()` registers the listener with
`EPOLLEXCLUSIVE`, which wakes one waiting loop per new connection instead
of all of them. kqueue has no equivalent, so on macOS every idle loop
wakes; with one loop per core that is at most a few dozen wasted
`kevent`/`accept` calls per burst, cheap next to the requests themselves.
One caveat of `EPOLLEXCLUSIVE`: it only chooses among loops that are
waiting in `epoll_wait()`. A loop that is busy is skipped, which is what we
want.

## Measurements

Run on an 18-core Apple M5 Pro (6 performance and 12 efficiency cores)
while other work kept the load average between 20 and 25, so these are
lower bounds rather than capacity figures. `scripts/scaling.sh` runs four
ab processes at once (one ab is single-threaded and tops out near 100k
requests/s) and rotates through the loop counts so that a change in load
affects them all alike.

| Loops | Requests/s, 50 clients | Speed-up | Requests/s, 400 clients | Speed-up |
|--:|--:|--:|--:|--:|
| 1 | 85,470 | 1.0x | 84,069 | 1.0x |
| 2 | 121,803 | 1.4x | 125,471 | 1.5x |
| 4 | 128,783 | 1.5x | 145,243 | 1.7x |
| 8 | 123,533 | 1.4x | 152,091 | 1.8x |
| 18 | 117,440 | 1.4x | 147,167 | 1.8x |

No errors in any run. Throughput levels off at about 150k requests/s from
four loops on. Doubling the ab processes to eight didn't raise it (143k
and 149k at 4 and 8 loops), so the client processes aren't the limit. The
machine is: the server, the clients and loopback TCP in the kernel all
compete for cores that other processes (fuzzers, at about 60% of a core
each) already keep busy. The table shows that the loops scale until the
CPU runs out. It doesn't show where they would stop on a quiet machine or
with clients on another host.

How evenly the shared listener spreads connections (counted with temporary
instrumentation; 100,000 keep-alive requests from 400 clients, so about
1,200 connections after the 100-requests-per-connection limit):

| Loops | Connections accepted per loop |
|--:|---|
| 4 | 153, 215, 347, 485 |
| 18 | 32 to 169 (median about 47) |

The spread is uneven, by up to about 5 times. With kqueue every loop wakes,
and the one that reaches `accept()` first takes the whole batch waiting in
the backlog (up to 64). An idle loop tends to win, and that is the
self-balancing property this design relies on: a loop that is busy serving
requests is late to the race and takes fewer new connections. What it
can't fix is imbalance after the fact. Connections never move, so a loop
that took a burst of long-lived connections keeps them. The
`max_requests_per_connection` limit (100 by default) bounds how long that
lasts for keep-alive clients.

## Limits and what would come next

- **Pinned connections.** No work stealing: a connection stays on its loop
  even if that loop is overloaded and another is idle. Moving a connection
  would mean moving its coroutine between threads, which the design
  deliberately avoids.
- **Handlers run on loop threads.** A slow handler now stalls only its own
  loop rather than the whole server, but it still stalls every connection
  on that loop. Handlers must be thread-safe, as with the thread pool.
- **The connection limit can be overshot slightly.** Loops check and then
  increment the shared count, so concurrent accepts can exceed
  `max_connections` by at most one per loop. An exact limit would need a
  compare-and-swap loop on every accept, for no practical gain.
- **On Linux, `SO_REUSEPORT` is the natural next step.** It removes the
  shared accept queue entirely and gives the kernel's even spread; a server
  could use it where it balances (Linux) and fall back to the shared
  listener elsewhere. Worth doing if profiling under real load showed accept
  contention, which these measurements don't.
