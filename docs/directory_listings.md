# Design note: directory listings

Phase 12's fourth stretch feature: `StaticFiles` can answer a request for a
directory that has no index file with an HTML page listing its contents,
instead of 404.

```cpp
router.get("/{path...}", http::StaticFiles{"www", {.directory_listing = true}});
```

The demo server turns it on with `--list-dirs`.

## What a listing shows

| Column | Content |
|---|---|
| Name | A link to the entry; directories end in `/`, and come first |
| Size | Bytes, for files |
| Last modified | UTC, to the minute |

Entries are sorted by byte order of their names, directories first. That
order is stable and needs no locale. A parent link (`../`) appears
everywhere except at the root.

## Decisions

- **Off by default.** A listing shows every file name in a directory,
  including files nothing links to: backups, drafts, exports. Turning it on
  should be a choice, as it is in nginx (`autoindex`) and Apache
  (`Options +Indexes`).
- **A listing shows only what the server would serve.** Each entry is
  checked the way a request for it would be:
  - Hidden names (`.env`, `.git`) are left out unless `serve_hidden` is set.
  - Symbolic links are resolved, and those leading outside the root are left
    out, just as a request through them gets 403.
  - Devices, sockets and FIFOs are left out.

  So a listing reveals no name that a request couldn't already confirm.
- **File names are untrusted input.** Anyone who can create a file in the
  served directory chooses its name, and a name can hold any byte but `/`
  and NUL:
  - **Display:** the text shown is HTML-escaped (`&`, `<`, `>`, `"`, `'`),
    so a file named `<script>…</script>` is shown, not run.
  - **Links:** the `href` is percent-encoded, which also covers `#`, `?` and
    `%`, characters that would otherwise change what the link points to.
    It is prefixed with `./`, so a file named `javascript:alert(1)` is a
    relative link, not a URL with a `javascript:` scheme.
  - **The directory's own path**, shown in the title and heading, is
    escaped too.
- **A Content-Security-Policy as a second line of defense.** Listings are
  sent with `default-src 'none'; style-src 'unsafe-inline'`. If escaping
  ever failed, the page still couldn't run a script, load a resource or
  send data anywhere. Only its own inline stylesheet is allowed.
- **Bounded size.** A listing shows at most `max_listing_entries` (10,000
  by default) entries and says so when it stops short. Which entries make
  the cut follows the order the file system returns them in, so the list
  is cut before it is sorted. A directory of a million files can't make
  the server build a page of a million rows.
- **Not streamed.** Sorting needs every entry before the first row can be
  written, so the page is built whole, within the entry limit above,
  rather than with the streamed bodies from the chunked-coding feature.
- **No validators.** A listing has no ETag or Last-Modified: its content
  depends on every entry's size and time, not just the directory's own
  modification time, so there is no cheap, correct validator.

## Testing

- **Unit tests** cover the listing's contents and order, the parent link,
  the redirect for a missing trailing slash, HEAD, and the entry limit.
- **Leaving entries out:** hidden files and symlinks leading out of the
  root are missing from listings, while a symlink staying inside is shown.
- **Escaping:** names with markup, quotes, `&`, `%`, `#`, `?` and a
  `javascript:` prefix, plus a directory whose own name holds markup.
- **Fuzzing:** the `static_files` fuzzer now serves its sandbox with
  listings on. The sandbox has a listed directory holding a hidden file and
  two symlinks leading out, all with the run's random token in their names.
  So a listing that showed any of them would fail the fuzzer's existing
  check that no response contains the token. With `serve_hidden` switched
  on deliberately, the corpus replay fails at once, which shows the check
  catches a leak.
