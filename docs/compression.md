# Design note: gzip compression

Phase 12's fifth stretch feature is response compression: `http::compression()`
is a middleware that gzips response bodies for clients that accept it.

```cpp
router.use(http::server_timing());   // Outermost: times compression too.
router.use(http::compression());     // {.level = 6, .min_size = 1024, .types = {...}}
```

The demo server turns it on by default; `--no-gzip` turns it off.

## When a response is compressed

All of these must hold:

| Condition | Why |
|---|---|
| The client accepts `gzip` (or `x-gzip`, or `*`) in `Accept-Encoding`, with a weight above 0 | Without the header, RFC 9110 lets a server pick any coding. But clients that send none, such as curl without `--compressed`, usually can't decode one |
| The status allows a body (not 1xx, 204 or 304) | Nothing to compress |
| The media type is listed in `types`: `text/*`, JSON, JavaScript, XML, WebAssembly, SVG, and any `+json` or `+xml` type | Images, video, fonts and archives are already compressed. gzipping them costs CPU for nothing |
| The body is at least `min_size` (1 KiB), or is streamed | gzip's header and trailer are 18 bytes, and small bodies hardly shrink. A streamed body's size isn't known, so it is always compressed |
| No `Content-Encoding` yet | Never encode twice |
| No `Cache-Control: no-transform` | Whoever set it wants the bytes sent exactly as they are |

A whole body that gzip makes bigger (random or already-compressed data
under a text type) is sent as it was.

Error pages are compressed like any other response: a large 404 is worth it.

## Decisions

- **A middleware, not part of the serializer.** Compression is a
  transformation of the representation, not of the message framing. As a
  middleware it is optional, ordered like other layers, and testable without
  a socket. The serializer then frames the result as usual:
  `Content-Length` for a whole body, chunked for a streamed one.
- **Content-Encoding, not Transfer-Encoding.** HTTP has both, but browsers
  only implement `Content-Encoding: gzip`. The trade-off is that the
  compressed body is a different representation, which has consequences
  for caching and validators, below.
- **`Vary: Accept-Encoding` exactly when the answer depends on it.** Every
  response that would be gzipped for a client that accepted gzip carries
  it, whether or not this client did. So a shared cache won't serve the
  gzipped variant to a client that can't decode it, nor the reverse. A
  small body or an image, which goes out the same whatever the client
  says, doesn't get it, because an unnecessary `Vary` splits cache entries
  for nothing. An existing `Vary` (from CORS, for example) is extended,
  not replaced.
- **Strong ETags become weak.** RFC 9110 says a strong ETag identifies the
  exact bytes, and gzipped bytes differ from the original. So a compressed
  response's `"tag"` becomes `W/"tag"`:
  - **Revalidation still works.** `If-None-Match` uses weak comparison, so
    the client's `W/"tag"` matches the file's current `"tag"` and gets a 304.
  - **Strong checks refuse it.** `If-Match` uses strong comparison, so
    `If-Match: W/"tag"` gets 412, as RFC 9110 requires. A client that wants
    to update a resource conditionally needs its strong tag, which comes
    with the uncompressed representation.

  A weak tag rather than a distinct strong one (`"tag-gzip"`, as Apache
  does) means `StaticFiles` needs no knowledge of compression, and a
  304's tag compares the same way whatever the client cached.
- **A 304 mirrors the variant the client has.** RFC 9110 says a 304 carries
  the `ETag` and `Vary` the 200 would have had. A 304 has no
  `Content-Type` to decide by, but the client's `If-None-Match` tells which
  variant it cached: if it holds the weak form of the current tag, the 304
  says `W/"tag"` and `Vary: Accept-Encoding`, as the 200 did.
- **Streamed bodies are flushed piece by piece.** A streamed response
  exists so the client gets each piece as it is produced. Each piece goes
  through zlib with `Z_SYNC_FLUSH`, which emits everything so far as
  complete deflate blocks, so the client can decode it at once. This
  compresses slightly worse than buffering, and a generator producing tiny
  pieces gets little compression. As with chunking, the generator chooses
  the piece size.
- **One encoder per streamed response, about 256 KiB.** zlib's deflate
  state is mostly its window (32 KiB) and hash tables. A whole body is
  compressed in one call, and its encoder is freed at once. A streamed one
  keeps its encoder until the stream ends. That limits how many large
  streams a server can afford to have open, and is the cost of
  compressing them at all.
- **Level 6 by default.** zlib's default, and the usual balance: level 9 is
  much slower for a few percent less, and level 1 is fastest. For static
  files, precompressing them once (`.gz` files next to the originals) would
  be better than compressing every response, and is left as future work.
- **`Accept-Encoding` parsing is order-independent.** A coding listed twice
  (as `gzip` and `x-gzip`, say) is accepted if either entry accepts it, and
  the same for `*`. An explicitly listed coding overrides `*`, so
  `gzip;q=0, *` refuses gzip. Malformed elements (`q=2`, `q=0.0001`,
  unknown parameters) are skipped rather than refusing the whole header.

## Not done

- Brotli and zstd, which compress better but need another library each.
- Precompressed static files (`index.html.gz`).
- Decompressing gzipped request bodies (`Content-Encoding: gzip` on a
  POST). These are passed to handlers as they arrive.

## Testing

- **Unit tests** (`tests/compression_test.cpp`) cover `Accept-Encoding`,
  weights, `*` and malformed elements, then every condition in the table
  above, `Vary`, ETags, both kinds of 304, and streamed bodies. A test-only
  helper decompresses with zlib's own decoder, so the checks don't trust
  the server's encoder. For streamed bodies, the tests also check that the
  first piece alone decodes to the first line.
- **Integration (both I/O models):** a gzipped whole body with the right
  `Content-Length`, a gzipped streamed body, and HEAD, pipelined on one
  connection, followed by a request that must still be framed correctly.
- **Fuzzing:** the `compression` target sends arbitrary bytes through the
  streaming encoder in fuzzer-chosen pieces and checks that zlib decodes
  them back exactly, after each early piece and at the end. It also checks
  that `Accept-Encoding` doesn't depend on the order of its elements. Two
  deliberate bugs confirmed the checks work: dropping the sync flush, and
  letting the last `*` win, each failed on the seed corpus. Designing that
  second check found an inconsistency, since fixed: with two `*` entries,
  the last one decided.
