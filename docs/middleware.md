# Design note: middleware

Phase 12's second stretch feature is a middleware chain: layers that run
around every request, for concerns that belong to no single route, such as
CORS headers, timing, authentication or security headers.

## The shape

A middleware is any callable taking the request and the rest of the chain:

```cpp
router.use([](const http::Request& request, http::Next next) {
    if (!request.headers.contains("Authorization")) {
        return http::Response::error(http::Status::Unauthorized);  // Answer without routing.
    }
    http::Response response = next(request);                         // Everything inside.
    response.headers.set("Cache-Control", "no-store");               // Adjust the result.
    return response;
});
```

The `Middleware` concept checks the signature at the `use()` call, so a
wrong lambda fails to compile there, with the concept named in the error.

```
           request                                           response
 ───────────────────────►  server_timing  ──────────────────────────────►
                         ┌───────────────────────────────────────────┐
                         │  cors                                     │
                         │   ┌───────────────────────────────────┐   │
                         │   │ routing: 404 / 405 / handler      │   │
                         │   └───────────────────────────────────┘   │
                         └───────────────────────────────────────────┘
```

- **Order:** the first middleware added is the outermost. It sees the
  request first and the response last, so `server_timing()` added first
  times everything else.
- **Scope:** middleware wraps routing, not just handlers, so it applies to
  404s and 405s too. That is what CORS needs: a preflight is an `OPTIONS`
  request that no route handles, and the CORS layer answers it before
  routing would turn it into a 405.
- **Exceptions:** each layer is run inside a `try`. An exception from a
  handler or a middleware becomes a 500 at that layer, so the layers
  outside it still get a response to adjust (a timing or CORS header on a
  500, for example). `Router::handle()` stays `noexcept`.
- **Concurrency:** middleware is called concurrently from the server's
  threads, like handlers, so it must be safe to call that way. The
  built-in ones keep no mutable state.

## Decisions

- **`Next` is a small handle, not a `std::function`.** It holds a pointer
  to the router and the index of the next layer, and calling it runs that
  layer. Building the chain therefore allocates nothing per request: each
  layer costs one `std::function` call (the stored middleware) and one
  `try`. `Next` is valid only during the call that received it, which is
  the only time a layer can use it anyway, since responses are returned
  synchronously.
- **A chain of the whole router, not of each route.** Per-route middleware
  is easy to add by wrapping a handler in a function, while a global chain
  is the only way to handle requests that match no route (CORS
  preflights, a 404 that needs a header). So the router gets the global
  chain, and per-route composition is left to ordinary functions.
- **Middleware sees the request as `const`.** To change it (rewrite a path,
  add a header for the layers inside), a layer copies it and passes the
  copy to `next`, as the API-version example in the tests does. The common
  case of only reading it costs no copy.
- **`next` may be called more than once, or not at all.** Not at all is how
  a layer answers on its own (authentication, a preflight); more than once
  allows retries.
- **No logging middleware.** The server already writes an access log line
  per request, at the connection level, where the bytes actually sent and
  the full duration (including time to read the request and write the
  response) are known. A middleware would see less, so the access log
  stays where it is.

## CORS

`http::cors(CorsOptions)` implements the server side of the Fetch
standard's CORS protocol:

| Request | Answer |
|---|---|
| Preflight (`OPTIONS` with `Origin` and `Access-Control-Request-Method`) from an allowed origin | `204` from the middleware itself, with `Access-Control-Allow-Origin`, `-Allow-Methods`, `-Allow-Headers` and `-Max-Age`. Routes need no `OPTIONS` handlers |
| Any other request from an allowed origin | The route's response, plus `Access-Control-Allow-Origin` (and `-Allow-Credentials`, `-Expose-Headers` if configured) |
| From another origin, or with no `Origin` | The route's response, untouched |

Points worth noting:

- **`Vary: Origin` whenever the answer depends on the origin,** including
  responses to other origins and to requests without `Origin`. Otherwise a
  shared cache could store the response without CORS headers and serve it
  to an allowed origin, or the reverse. With `"*"` and no credentials the
  answer is the same for everyone, and `Vary` is left alone. Existing
  `Vary` values are kept, and a field already listed isn't repeated.
- **Credentials imply naming the origin.** Browsers refuse
  `Access-Control-Allow-Origin: *` on a request with cookies, so with
  `allow_credentials` the middleware echoes the (allowed) origin instead.
  That is why credentials need the origins listed: with `"*"` the origin
  echoed would be any website's, letting every site read responses made
  with the user's cookies. `cors()` throws `std::invalid_argument` for
  that combination. (Until 1.0.2 it was accepted.)
- **Disallowed origins get the route's normal response, not a 403.** CORS
  only tells the browser what a script may read. It isn't access control:
  any non-browser client can send the same request. Refusing on the server
  would suggest otherwise.
- **Preflights are answered with the configured lists, not checked against
  them.** The browser compares the requested method and headers with the
  allowed ones and refuses the real request itself, as the standard
  intends.
- **Header names are validated** when the middleware is created, so a
  mistake in configuration fails at startup rather than as a 500 on the
  first request.

## Server-Timing

`http::server_timing()` adds `Server-Timing: app;dur=<ms>`, the time spent
in the rest of the chain, which browsers show in their developer tools
alongside network timing. The header is added rather than set, so a
handler can report its own metrics (`db;dur=12`) next to it.

## Compression

`http::compression()` gzips responses for clients that accept it. It has
its own design note: [compression.md](compression.md).

## In the demo server

`app/main.cpp` adds `server_timing()` to every response, then
`compression()` unless `--no-gzip` is given, and `cors()` for each
`--cors ORIGIN` given on the command line.

## Testing

`tests/middleware_test.cpp` covers the order of layers, short-circuiting,
request rewriting, calling `next` twice, exceptions at both levels, and
each CORS rule above. An integration test sends a preflight and the
request it allows, pipelined on one connection, to both I/O models.
