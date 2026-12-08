# Design note: chunked transfer coding

Phase 12's third stretch feature is `Transfer-Encoding: chunked` (RFC 9112,
section 7.1), in both directions:

- **Requests:** clients can upload a body whose length they don't know in
  advance. The parser decodes it as it arrives.
- **Responses:** handlers can return a body produced while it is sent, for
  output whose length isn't known up front (generated reports, long
  listings). The server sends it chunked.

Chunked framing is also where request smuggling lives: when a proxy and a
server disagree about where a chunked body ends, the leftover bytes become
a second request that only one of them sees. So most of the decisions below
are about leaving no room for that disagreement.

## Requests

```
POST /upload HTTP/1.1
Host: example.com
Transfer-Encoding: chunked

5;ext=1        chunk size in hex, optional extensions
hello
6
 world
0              last chunk
Checksum: abc  optional trailer fields
               empty line
```

The parser has four new states after the headers: `ChunkSize`,
`ChunkData`, `ChunkDataEnd` (the CRLF after the data) and `Trailers`. Like
the rest of the parser, they work on whatever bytes have arrived, so a
request split at any byte gives the same result. Once the body is
complete, `Transfer-Encoding` is replaced by `Content-Length` with the
decoded length, as RFC 9112's decoding algorithm (section 7.1.3) describes.
A handler sees the same kind of request whichever way the body was sent.

### Decisions

| Situation | Answer | Why |
|---|---|---|
| Both `Transfer-Encoding` and `Content-Length` | 400 | RFC 9112 allows either rejecting or letting `Transfer-Encoding` win. Rejecting leaves nothing for two parsers to disagree on |
| `chunked` not the final coding (`gzip` alone, `chunked, gzip`) | 400 | The body's length can't be determined: RFC 9112 requires 400 |
| `chunked` twice | 400 | Not allowed by RFC 9112 |
| Another coding under `chunked` (`gzip, chunked`) | 501 | Readable, but the body would still be compressed, and decoding it isn't implemented |
| `Transfer-Encoding` in an HTTP/1.0 request | 400 | HTTP/1.0 has no transfer codings, so RFC 9112 says the framing can't be trusted |
| A bare LF or CR in chunked framing | 400 | See below |
| Malformed chunk extensions | 400 | See below |
| The coding name in another case (`Chunked`) | Accepted | Coding names are case-insensitive |

**Strict line endings.** The request line and headers accept a bare LF as a
line ending, which RFC 9112 allows. Chunked framing doesn't: every
chunk-size line, the CRLF after each chunk's data, and each trailer line
must end in exactly CRLF. Leniency here, such as accepting `\n` or a lone
`\r` after the data, is exactly the kind of mismatch that lets a front end
and a back end disagree about where a chunk ends.

**Chunk extensions are parsed, not skipped.** Extensions (`;name=value`)
have no defined meaning and are ignored, as RFC 9112 allows. But they are
checked against the grammar (tokens, or quoted strings with escapes) rather
than skipped to the end of the line, for the same reason: a parser that
skips anything up to a newline can be fed a line that a stricter parser
reads differently.

**Trailers stay separate.** Trailer fields go to `Request::trailers` and are
never merged into the headers, so a trailer can't change routing or
framing. A trailer named `Content-Length` is just data.

### Limits

| Limit | Applies to | Answer |
|---|---|---|
| `max_body_bytes` | The decoded body. Checked at each chunk-size line, before its data arrives | 413 |
| `max_chunk_line` (1 KiB) | Each chunk-size line, including extensions, even before it is complete | 400 |
| `max_header_bytes`, `max_header_count` | Headers and trailers together | 431 |

A chunk size is parsed one hex digit at a time and refused as soon as it
exceeds the body limit, so even a size line of a thousand `F`s can't
overflow. The number of chunks isn't limited: a body of tiny chunks costs
CPU, not memory, and the per-request deadline already bounds how long a
client can keep sending.

## Responses

A handler returns a streamed body with `Response::streaming`:

```cpp
router.get("/count/{count}", [](const http::Request&, const http::PathParams& params) {
    const std::size_t count = parse_count(params);
    return http::Response::streaming(http::Status::Ok, "text/plain",
        [count, line = std::size_t{0}]() mutable -> std::optional<std::string> {
            if (line == count) {
                return std::nullopt;                        // The end of the body.
            }
            return std::format("line {}\n", ++line);       // The next piece.
        });
});
```

`Response::stream` is a `std::function` that returns the next piece, or
`nullopt` at the end. It is a pull model: the server asks for a piece when
it is ready to send one, so only one piece is in memory at a time and a slow
client slows the producer down rather than filling a buffer.

One `ResponseWriter` turns a `Response` into the blocks to send, for both
I/O models: first the status line and headers (with the whole body, for an
ordinary response), then one block per piece. The thread pool writes each
block with a blocking `write`, and the event loop with `co_await`ed
non-blocking writes. So framing decisions live in one place.

### Decisions

- **Framing depends on the client.** HTTP/1.1 clients get
  `Transfer-Encoding: chunked`. HTTP/1.0 clients don't understand chunked,
  so they get the raw data, ended by closing the connection, and the
  response says `Connection: close` even if they asked for keep-alive.
- **The serializer owns framing.** `Content-Length` and `Transfer-Encoding`
  set by a handler are ignored, and the serializer writes the ones that
  match the body. A handler can't make the framing disagree with what is
  sent.
- **HEAD gets the same headers, without running the stream.** A HEAD
  response says `Transfer-Encoding: chunked`, as the GET would, and the
  generator is never called.
- **A failing stream ends the connection.** By the time a piece is
  requested, the status line has gone out, so a 500 is no longer possible.
  If the stream throws, the server reports the error and closes the
  connection. For a chunked body the missing last chunk tells the client
  the body is incomplete. A close-delimited body (HTTP/1.0) would look
  complete, so that connection is reset (RST) instead.
- **One chunk per piece.** Pieces aren't coalesced. Coalescing would save
  writes for tiny pieces but delay pieces from a generator that produces
  them slowly. So the generator chooses the size. A million one-line
  pieces (about 22 MB) stream in about 0.6 seconds.
- **Empty pieces are skipped.** An empty chunk would end the body.
- **The generator runs on a server thread.** It holds its worker (thread
  pool) or its event loop while it runs, so it should produce each piece
  promptly rather than wait for something.

## Not done

- Trailers on responses.
- Decoding `gzip` or other codings under `chunked`: 501.
- `Expect: 100-continue`. Clients that send it (curl does for large or
  chunked uploads) wait about a second before sending the body anyway.
- Streaming large static files: `StaticFiles` still reads whole files. A
  file's length is known, so that would need a streamed body with a
  Content-Length, not chunked coding.

## Testing

- **Parser:** unit tests cover decoding, extensions, trailers, every
  refusal in the table above, the limits, and the same result however the
  input is split.
- **Serializer:** unit tests cover chunk encoding, the three framings, and
  ignoring framing headers set by handlers.
- **Integration (both I/O models):** a chunked response followed by a
  pipelined request; HEAD; an HTTP/1.0 client; a failing generator; and a
  chunked upload sent in two writes.
- **Fuzzing:** the fuzzer found one inconsistency within its first
  minute: a too-long trailer line ending in a bare LF got 400 or 431
  depending on whether it arrived whole or in pieces. Size limits are now
  checked before line endings. The `request_parser` fuzzer now also checks that headers and
  trailers stay within the limits and that no request leaves the parser
  with `Transfer-Encoding`. It also re-encodes every decoded body with the
  server's own chunk encoder and checks that it parses back to the same
  bytes.
