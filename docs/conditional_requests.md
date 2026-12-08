# Design note: conditional requests

Phase 12 adds conditional requests (RFC 9110, section 13): a client that
already has a copy of a resource can ask the server to send it only if it
has changed (`If-None-Match`, `If-Modified-Since`), or to act only if it is
still the version the client saw (`If-Match`, `If-Unmodified-Since`). The
common case is a browser revalidating its cache. The answer is a `304 Not
Modified` with headers and no body, instead of the whole file.

## Pieces

| Piece | Where | What it does |
|---|---|---|
| `parse_http_date()` | `http/http_date.hpp` | Parses all three HTTP date formats, which RFC 9110 requires recipients to accept |
| `EntityTag` | `http/conditional.hpp` | A strong or weak entity tag, with RFC 9110's strong and weak comparison |
| `evaluate_preconditions()` | `http/conditional.hpp` | Evaluates the four `If-*` headers against a resource's `Validators` and says: proceed, 304 or 412 |
| `StaticFiles` | `src/static_files.cpp` | Sends `ETag` and `Last-Modified` with every file, and evaluates preconditions before reading the file |

`evaluate_preconditions()` doesn't depend on `StaticFiles`: any handler
that can describe its resource's current version can use it:

```cpp
router.get("/report", [&](const http::Request& request) {
    const http::Validators current{.etag = report.etag(), .last_modified = report.updated()};
    switch (http::evaluate_preconditions(request, current)) {
    case http::Precondition::NotModified: return http::Response{.status = http::Status::NotModified};
    case http::Precondition::Failed:      return http::Response::error(http::Status::PreconditionFailed);
    case http::Precondition::Proceed:     break;
    }
    return render(report);
});
```

## Evaluation order

When a request has several of these headers, RFC 9110 (section 13.2.2)
fixes the order, and some headers are ignored when others are present:

1. `If-Match` (strong comparison) fails with 412 if the current tag isn't
   listed. Without it, `If-Unmodified-Since` fails with 412 if the resource
   changed after the given date.
2. `If-None-Match` (weak comparison) answers 304 to GET and HEAD, or 412 to
   other methods, if the current tag is listed. Without it,
   `If-Modified-Since` answers 304 to GET and HEAD if the resource hasn't
   changed since the given date.

So a failed precondition outranks a 304, and an entity tag outranks a date:
tags are exact, while dates have one-second resolution.

## Decisions

- **Strong ETags from size and modification time.** The tag is the file
  size and its modification time in nanoseconds, in hex, as nginx does.
  Strong, because a weak tag can never satisfy `If-Match`, which uses strong
  comparison. On APFS, ext4 and XFS, which record nanoseconds, two versions
  of a file can't share both values unless something resets the time on
  purpose. Hashing the contents would be exact, but would mean reading every
  file to answer a request that otherwise needs only `stat()`.
- **No file read for a 304.** The validators come from the file's metadata,
  so revalidating a cached file costs a `stat()` instead of a read.
- **Malformed headers err on the safe side.** RFC 9110 doesn't say what to
  do with an `If-None-Match` or `If-Match` that isn't a valid list. Here a
  malformed list matches nothing: `If-None-Match` then sends the full
  response (never a wrong 304) and `If-Match` fails with 412 (never a
  precondition passed by accident). `If-Unmodified-Since` likewise fails
  when there is no modification date to compare with. Invalid dates, and
  dates sent more than once, are ignored, as the RFC requires.
- **Dates in the future are ignored.** An `If-Modified-Since` later than the
  server's clock can't have come from an earlier response, so it says
  nothing about the client's copy. Equally, `Last-Modified` is never later
  than the response's `Date`: a file with a modification time in the future
  is reported as modified now.
- **Strict date parsing.** Names are case-sensitive, as the grammar says,
  and impossible dates (31 Feb) and leap seconds are refused. The day of the
  week isn't checked against the date. A refused date is ignored, so the
  worst case is a full response instead of a 304.
- **304s carry the validators.** A 304 has the `ETag` and `Last-Modified`
  that a 200 would have, so a cache can update its stored headers. Its
  `Content-Length` is omitted, which the serializer already did for
  statuses that can't have a body.

## Not done

- `Range` and `If-Range`: no partial responses yet.
- `Cache-Control` and `Expires`: the server doesn't tell clients how long
  to cache, so browsers use their heuristics and revalidate with these
  headers.
- A file can change between the `stat()` that produced its validators and
  the read. The read catches a change in size; a same-size change in that
  window would be sent with the old tag, and corrected on the next request.

## Testing

Unit tests cover date parsing (all three formats, two-digit years,
malformed and impossible dates), tag comparison (the table in RFC 9110,
section 8.8.3.2) and each step of the evaluation order. `StaticFiles`
tests check that tags change with the file and that 304 and 412 are
answered. An integration test sends a conditional request followed by a
normal one on the same connection, with both I/O models, to check that the
bodiless 304 keeps the connection's framing intact. The `conditional`
fuzzer checks that dates and tags round-trip through formatting, and that
no `If-*` value can produce a 304 or pass a precondition unless it actually
names the current tag or a valid date.
