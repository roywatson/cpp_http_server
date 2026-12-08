# Design note: TLS

Phase 12's last stretch feature is HTTPS: TLS 1.2 and 1.3 through OpenSSL,
on both I/O models.

```cpp
http::ServerConfig config;
config.tls = http::make_tls_context({.certificate_chain = "fullchain.pem",
                                     .private_key = "privkey.pem"});
http::Server server{std::move(config), std::move(router)};
```

The demo server takes `--tls-cert` and `--tls-key`, and
`scripts/make-dev-cert.sh` makes a self-signed certificate to try it with.

## The shape

```
             Connection (thread pool)  /  EventLoop::Connection (coroutine)
                         │  read_some, write_some, wants()
                         ▼
                 detail::Transport ── plain: straight to the Socket
                         │
                   TLS: SSL_read_ex / SSL_write_ex
                         │
                 a custom BIO ──────► Socket::read_some / write_some
```

- **`TlsContext`** (public) wraps OpenSSL's `SSL_CTX`: the certificate,
  the key, and settings shared by every connection. It is created once,
  loads and checks the files up front, and throws `TlsError` naming the
  file and OpenSSL's reason. So a bad certificate stops the server at
  startup, not at the first connection.
- **`detail::Transport`** (private) is a connection's byte stream: a socket
  and, with TLS, its `SSL` session. Both I/O models read and write through
  it, so the HTTP code above it is the same for HTTP and HTTPS. Neither
  model knows about OpenSSL.
- **The public headers don't include OpenSSL's.** `ssl_ctx_st` is declared
  forward, so code using the library doesn't need OpenSSL's headers, and
  OpenSSL is linked privately.

## Decisions

- **The handshake happens on the first read.** The server's session is put
  in accept state, so the first `SSL_read_ex` performs the handshake. A
  connection mid-handshake looks to the HTTP code like one whose request
  hasn't arrived yet, and is timed out the same way, by the idle timeout.
  No separate handshake state is needed in either I/O model, and a slow or
  stalled handshake (a slowloris on TLS) costs the same bounded wait as an
  idle connection.
- **A custom BIO over `Socket`, not OpenSSL's socket BIO.** OpenSSL's own
  socket BIO writes with `write(2)`, which raises SIGPIPE when the client
  has gone, killing the process on Linux. Going through `Socket` keeps its
  `MSG_NOSIGNAL`. It also keeps `Socket`'s error codes, which already tell a
  blocking socket's timeout (`timed_out`) from a non-blocking socket's
  `operation_would_block`, so `Transport` reports the same errors as
  `Socket`. The thread pool's timeouts and the event loop's waits work
  unchanged.
- **Either direction can block either operation.** With TLS, a read may need
  to write (handshake messages), and a write may need to read. After
  `operation_would_block`, `Transport::wants()` says which readiness to wait
  for, and the event loop waits for that instead of assuming Read for reads
  and Write for writes. That `wants()` is right for plain connections too
  was caught by an existing test: before the fix, a plain connection's
  blocked write waited for readability, and the slow-reader test hung.
- **Writes are retried with the same bytes.** OpenSSL requires a write that
  would block to be retried with the same data. The event loop's write loop
  already retries the unsent remainder of the same block, and
  `SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER` allows the buffer's address to
  differ. `SSL_MODE_ENABLE_PARTIAL_WRITE` lets `write_some` return after
  part of a large block, like `send`.
- **TLS 1.2 minimum, no renegotiation.** TLS 1.0 and 1.1 are deprecated
  (RFC 8996). Renegotiation, possible in TLS 1.2, would let a client make
  the server do repeated expensive handshakes on one connection.
- **ALPN selects `http/1.1`, or nothing.** A client offering `h2` and
  `http/1.1` gets `http/1.1`. One offering only `h2` gets no ALPN answer
  rather than a fatal alert, and can carry on with HTTP/1.1 or give up.
  Browsers offer both.
- **A close without close_notify is a normal end of stream.** Many clients
  just close the TCP connection. Truncation attacks don't apply: HTTP's
  framing (`Content-Length`, chunked) already says whether a message was
  complete. With `SSL_OP_IGNORE_UNEXPECTED_EOF`, such a close is a plain
  end of stream rather than an error.
- **The server sends close_notify.** Closing a connection after
  `Connection: close` or a close-delimited body sends close_notify, then
  FIN. For an HTTP/1.0 client's close-delimited body, that is how the
  client can tell the body is complete. As in plain HTTP, the server then
  discards the client's remaining input before closing (so its response
  isn't lost to an RST). It reads those bytes from the socket without
  decrypting them, since they are thrown away.
- **Failed handshakes aren't errors.** Plain HTTP sent to the TLS port,
  port scanners and broken clients fail the handshake. That is the
  client's problem, so it ends the connection without being reported
  through `on_error`. The client gets OpenSSL's alert, never an HTTP
  response.
- **A handshake in progress isn't idle.** Under load, the thread pool
  closes idle connections so waiting ones get a worker. A connection
  whose handshake has begun but not finished (`Transport::handshaking()`)
  has no request bytes yet either, but closing it would waste the
  handshake. So it keeps its worker until its request arrives or its idle
  deadline passes. Before this, about 2% of requests failed when 200 TLS
  clients shared 64 workers; see [benchmarks.md](benchmarks.md).
- **No 503 before a handshake.** When the server has no room for a
  connection (the thread pool's queue is full, or the event loops are over
  their connection limit), a plain connection gets a quick `503` with
  `Retry-After`. A TLS client couldn't
  read it before a handshake, and the handshake is the work there's no
  room for, so with TLS such connections are closed instead (and logged as
  503).
- **Less memory per idle connection.** `SSL_MODE_RELEASE_BUFFERS` frees a
  session's read and write buffers (about 34 KiB) while it is idle. That
  matters for the event loops, whose point is many idle connections.
- **Error queue hygiene.** OpenSSL's error queue is per thread, and each
  thread serves many connections. It is cleared before each operation and
  after each failure, so one client's error never appears to belong to
  another's.

## Portability

The code uses only API common to OpenSSL 3.0 (Ubuntu 24.04) and 4.x
(Homebrew), and the test matrix runs on both. Two differences showed up:

- `SSL_set1_host` is deprecated in OpenSSL 4. The test client uses
  `X509_VERIFY_PARAM_set1_host`, which both have.
- In OpenSSL 3.0, `SSL_set_tlsext_host_name` is a macro containing a
  C-style cast, which GCC's `-Wold-style-cast` rejects. The test client
  calls `SSL_ctrl` directly, which is what the macro expands to.

macOS's own `curl` (LibreSSL 3.3.6) fails TLS 1.3 handshakes with OpenSSL 4
servers, including OpenSSL's own `s_server` with the same certificate. So
the fault is between those two libraries, not in this server, and none of
the server-side settings tried (signature algorithms, groups, ciphers,
tickets, certificate compression) changed it. It works over TLS 1.2, and
OpenSSL clients and Python's `ssl` work.

## Not done

- HTTP/2, which ALPN would negotiate.
- Reloading certificates without a restart (for renewals).
- Client certificates (mutual TLS).
- Redirecting plain HTTP to HTTPS, which needs a second listener.
- OCSP stapling and session-resumption tuning beyond OpenSSL's defaults.

## Testing

`tests/tls_test.cpp` runs a TLS server on each I/O model and talks to it
with a TLS client built directly on OpenSSL (in `tests/support/tls.cpp`).
The client verifies the server's certificate and name. Certificates are
made at run time (a P-256 key and a self-signed certificate for
`localhost`), so no key is checked in. The tests cover:

- loading errors: a missing file, a non-PEM file, a key for another
  certificate;
- keep-alive, pipelining, TLS 1.2 and 1.3, and each ALPN case;
- 4 MiB response bodies, whole and streamed, which fill the socket buffers
  so writes would block and resume;
- a 512 KiB request body;
- close_notify after `Connection: close` and after a close-delimited body;
- plain HTTP to the TLS port (no HTTP response, no error reported, and the
  server keeps serving);
- a silent client and a stalled ClientHello (closed by the idle timeout);
- a busy thread pool keeping a connection mid-handshake rather than
  shedding it;
- stopping with TLS connections open;
- 8 clients making 40 connections at once, which under TSan checks the
  shared `SSL_CTX`.

All of it passes on macOS (OpenSSL 4.1) and Linux (OpenSSL 3.0), under ASan,
UBSan and TSan.

By hand: `openssl s_client` (TLS 1.3, ALPN `http/1.1`, certificate
verified), and curl over TLS 1.2 to both I/O models: a gzipped chunked
stream, a 400 KB chunked upload echoed back intact, and two requests on
one reused connection. Python's `http.client` also made three requests
on one connection.
