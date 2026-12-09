# HTTP & Micro REST Service Primitives (`net.http`)

A comprehensive demonstration of HTTP client/server data structures, request routing, status code semantics, header management, and multipart/form-data encoding and decoding in Koloq.

## Features Covered

1. **HTTP Methods & Status Codes**: Using `net.http.Method` (`GET`, `POST`, `PUT`, `DELETE`), method string parsers (`method_from_string`), and RFC status constants (`STATUS_OK`, `STATUS_CREATED`, `STATUS_BAD_REQUEST`, `STATUS_NOT_FOUND`, `STATUS_INTERNAL_ERROR`).
2. **Request / Response Lifecycle**: Constructing typed `net.http.Request` and `net.http.Response` objects with target URLs, case-insensitive headers (`Headers.set()`, `Headers.get()`), and byte body buffers.
3. **Micro REST Dispatcher**: Implementing an in-process REST router pattern matching against HTTP methods and request paths (`/api/v1/health`, `/api/v1/items`, `/api/v1/items/:id`, and 404 handler).
4. **Multipart Form-Data (`net.http.MultipartBuilder` & `parse_multipart`)**:
   - Building RFC-7578 multipart bodies containing text form fields and binary file uploads with custom MIME types (`image/png`).
   - Applying multipart bodies and boundary headers to HTTP requests (`apply_to(req)`).
   - Parsing received multipart payloads back into structured form fields and `net.http.FormPart` file representations.

Not shown here, because it needs a peer on the network: `Client` and `Server` decode a body
received with `Transfer-Encoding: chunked` (guide, chapter 80, Limitations).

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_http_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

