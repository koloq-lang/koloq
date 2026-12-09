# RFC-3986 URL Parser, Sanitizer & Query Builder (`net.url`)

A comprehensive demonstration of RFC-3986 Uniform Resource Locator parsing, component inspection, URL mutation, relative reference resolution, and query string manipulation in Koloq.

## Features Covered

1. **Full URL Parsing**: Parsing absolute and relative URLs into typed `net.url.Url` instances with scheme, credentials (`username`, `password`), `host`, `port`, `path`, `raw_query`, and `fragment`.
2. **Safe Component Access**: Using `has_port()`, `has_query()`, `has_fragment()`, and catching `net.url.UrlException` when querying absent components.
3. **URL Sanitization & Mutation**: Modifying components in-place (`set_scheme`, `set_host`, `set_port`, `set_path`, `set_fragment`) and re-serializing via `to_string()`.
4. **Query Parameter Management (`net.url.Query`)**:
   - Decoding raw query strings (`decode_query`).
   - Querying presence (`has_query_param`), first value (`query_param`), and multi-valued keys (`query_param_all`).
   - In-place query modifications (`set_query_param`, `add_query_param`, `remove_query_param`).
5. **Form URL & Percent Encoding**:
   - Decoding `application/x-www-form-urlencoded` data (`decode_form`) with automatic `+` to space conversion.
   - Low-level percent-encoding of special characters via `encode_component()` and `decode_component()`.
6. **Relative Reference Resolution**: Standard RFC-3986 §5.2 resolution of relative paths and fragments against a base URL (`net.url.resolve()`).

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_url_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

