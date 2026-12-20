# 80. `net.http`

`net.http` is an HTTP/1.1 client and server, built on [`net`](78-net.md) (TCP),
[`net.url`](82-net.url.md) (URLs) and [`net.tls`](104-net.tls.md) (`https://`).

```koloq
import net.http
```

The examples also use [`net.url`](82-net.url.md), [`time`](76-time.md) and [`net.tls`](104-net.tls.md):

```koloq
import net.url
import net.tls
import time
```

The examples that reach a server or start one are shown without running: they need the
network.

## 80.1 Client

```koloq
var client : net.http.Client = net.http.Client()
client.set_timeout(time.Duration.from_seconds(10))
client.set_default_header("User-Agent", "my-app/1.0")
client.set_follow_redirects(5)   // max hops; 0 disables
```

```koloq no-check
var resp : net.http.Response = client.get(net.url.parse("https://example.com/api"))
io.println("status={resp.status()}")
io.println(resp.text())
```

`get(url)`/`post(url, body)` are convenience wrappers over the general form:

```koloq no-check
var req : net.http.Request = net.http.Request(net.http.Method.POST, url)
req.headers().set("Content-Type", "application/json")
req.set_body(json_bytes)
var resp : net.http.Response = client.send(req)
```

### Time limits and a proxy

`set_timeout(d)` sets two limits at once, which may be set apart:

```koloq
client.set_connect_timeout(time.Duration.from_seconds(30))  // reaching the server, TLS included
client.set_read_timeout(time.Duration.from_seconds(60))     // each read without a byte
```

The read limit bounds each read, in HTTP as in HTTPS, never the whole response.

**A proxy is used only when the client is given one** — a program never goes through a
proxy it did not ask for:

```koloq
client.set_proxy("http://proxy.acme.com:3128")      // http:// only; user:pass@ allowed, never shown
client.set_no_proxy(["localhost", ".acme.com"])     // these hosts are reached directly
client.proxy_from_environment()                     // or: HTTPS_PROXY, HTTP_PROXY, NO_PROXY
```

`proxy_from_environment` reads `HTTPS_PROXY` for an `https://` URL and `HTTP_PROXY` for an
`http://` one (or their lowercase forms), and `NO_PROXY`; the loopback never goes through
the environment's proxy. An `https://` request goes through a `CONNECT` tunnel, TLS being
checked against the server, not the proxy; an `http://` one is sent to the proxy whole.
`NO_PROXY` follows curl and Go: `*`, a name and its subdomains (`acme.com` covers
`git.acme.com`), an IP address, `host:port`; no CIDR ranges.

### Redirects, a bound on the body, the addresses

A followed redirect is made as RFC 9110 says:

- a `301`, `302` or `303` becomes a `GET` without its body (a `HEAD` stays a `HEAD`); a `307`
  or `308` keeps the method and the body;
- **never from `https` to `http`**: such a redirect throws `RedirectRefusedException`;
- the request's headers are kept on the same origin (scheme, host and port); **to another
  origin, `Authorization`, `Cookie` and `Proxy-Authorization` are dropped**, as browsers do,
  so a redirect never carries a token to another site;
- past the number of hops, the `3xx` is returned as it is;
- `resp.url()` is the URL that gave the response: the request's, or the last redirect's.

A client that must say yes to each hop, bound what it reads, or connect only to addresses it
checked has three more settings:

```koloq no-check
client.set_redirect_check(|from_url : string, to_url : string| -> bool { allowed(to_url) })
client.set_max_body(1048576)        // a body over 1 MiB: BodyTooLargeException, nothing returned
client.set_resolver(checked_addresses)   // fn(host) -> array<struct net.addr.IpAddr>
```

`set_resolver` replaces the system's resolution, for the request and for each redirect: the
client connects to the first address it gives that accepts, with no second resolution, and TLS
still sends and checks the host's name. Together with `net.addr.is_public`
([79](79-net.addr.md)), it keeps a request off the internal addresses whatever the name
resolves to (through a proxy, the proxy resolves). `send_streaming` follows no redirect and
reads the body as it is asked for: count what you read there.

## 80.2 `Request`/`Response`

```koloq no-check
fn method() -> enum Method / url() -> net.url.Url          // Request only
fn url() -> string                                          // Response: the URL that answered (after redirects)
fn status() -> int32                                        // Response only
fn headers() -> Headers
fn set_body(data: array<uint8, 0>) / body() -> array<uint8, 0>
fn set_body_reader(source: io.stream.Reader)   // a body sent chunked: a Request's by the client (§80.2bis), a Response's by the server (§80.3)
fn text() -> string                        // body as text (UTF-8, else Latin-1); freely re-callable
fn body_reader() -> io.stream.Reader       // single-use; over the body already in memory
```

A `Response` is built with its status, `net.http.Response(200)`; the constants
`STATUS_OK` (200), `STATUS_CREATED` (201), `STATUS_NO_CONTENT` (204), `STATUS_BAD_REQUEST`
(400), `STATUS_UNAUTHORIZED` (401), `STATUS_FORBIDDEN` (403), `STATUS_NOT_FOUND` (404) and
`STATUS_INTERNAL_ERROR` (500) name the common ones.

`Headers`: `has(name)`, `get(name) -> string`, `get_all(name) -> array<string,0>`,
`add(name, value)`, `set(name, value)` (replaces), `remove(name)`, `names()`. Name
lookup is case-insensitive, per the HTTP spec.

```koloq no-check
export enum Method { GET, POST, PUT, DELETE, PATCH, HEAD, OPTIONS }
```

`net.http.method_from_string(s)` reads a method from its name, in any case (`"post"`), and
throws `HttpException` for an unknown one.

## 80.2bis Streaming

`send` reads the whole body before it returns. **`send_streaming`** returns as soon as
the status line and the headers are read; the body stays on the connection and is read
**as it is asked for** — a server-sent event stream, a model answering token by token, a
large download:

```koloq no-check
import net.sse

using (resp = client.send_streaming(req)) {     // closed on the way out, early or not
    for var ev in net.sse.events(resp.body_reader()) {   // each event as it arrives
        io.print(ev.data)
        io.flush()
    }
}
```

```koloq no-check
export class StreamingResponse {
    fn status() -> int32
    fn headers() -> Headers
    fn body_reader() var -> io.stream.Reader    // UTF-8 text, decoded as it arrives; single-use
    fn read_bytes(max: int32) var -> array<uint8>   // the raw bytes; [] at the end
    fn read_all_bytes() var -> array<uint8>
    fn read_all() var -> string                 // the rest as text: UTF-8, or one character per byte
    fn at_end() -> bool                         // the body was read to its end
    fn close()                                  // closes the connection; idempotent
}
```

- The body ends as HTTP/1.1 says: `Content-Length` bytes, the last chunk of a `chunked`
  body, or the server closing the connection when it gives neither; a `HEAD`, a `1xx`, a
  `204` or a `304` has none. The connection closes by itself at the end of the body.
- `body_reader()` decodes UTF-8 across network reads (a character cut between two reads
  is kept until it is complete) and throws `HttpException` on bytes that are not UTF-8;
  `read_bytes` gives the bytes as they are. Use one or the other, not both.
- A server that closes before the end it announced, or a malformed chunk, throws
  `HttpException` from the read: a cut body is never taken for a short one.
- The client's read limit (`set_read_timeout`, or `set_timeout`) bounds **each read** of the
  socket, not the whole body: a stream may last as long as it keeps sending.
- `send_streaming` follows no redirect: a `3xx` comes back as it is.

A **request body can be streamed** too: `set_body_reader(source)` sends it chunked, one
chunk per `read` of `source` (its text encoded as UTF-8), so it is never in memory at
once and its length need not be known. Such a request is sent once and not replayed on a
redirect. A file is read this way through `io.file.reader` ([68.3](68-io.md#683-files-iofile));
`has_body_reader()` tells whether a request's body is streamed.

```koloq no-check
import io.file

var req : net.http.Request = net.http.Request(net.http.Method.POST, url)
req.set_body_reader(io.file.reader("big.ndjson"))      // any io.stream.Reader
var resp : net.http.Response = client.send(req)
```

A `StreamingResponse` is `Closeable`: `using (resp = …) { … }` closes its body when the block
is left, however it is left ([37.12](37-exceptions.md#3712-closing-a-resource-with-using)).

## 80.3 Server

```koloq no-check
var server : net.http.Server = net.http.Server()
fn health(req : net.http.Request) -> net.http.Response {
    var resp : net.http.Response = net.http.Response(200)
    resp.set_body("OK".bytes())
    return resp
}

server.route(net.http.Method.GET, "/health", health)
server.fallback(| req : net.http.Request | -> net.http.Response { net.http.Response(404) })
server.listen("0.0.0.0:8080")   // blocking
```

`route(method, path, handler)` registers an **exact** method+path match (no path
parameters or wildcards). `listen(addr)` blocks the calling actor/thread.

**Each connection is served in an actor of its own**, so a slow client does not hold the
others, and the handlers run **concurrently**. A handler is ordinary code: if it touches a
module global, it shares that global with the handlers running at the same time, and a
read followed by a write can lose an update (see [Module Globals](39-actor-classes.md#397-module-globals)).
Keep state that handlers share in an actor that owns it, and send it messages. The same
holds for a resource -- a file, a socket, a process: a handler reads its request and holds no
such object; the resource lives in an actor, which the handler calls. Each connection's
actor gets its own copy of the handlers: a handler that captures an object receives a copy
of it for each connection. An object of an exclusive class
([31.11](31-classes.md#3111-objects-never-copied-exclusive-class)) is never copied but
**given**: the first connection's actor would receive it and empty the original, leaving
the next ones a closed object -- a handler captures none.

`listen(addr)` is `bind(addr)` then `serve()`, which can be called apart: `bind`
returns the port the listener got, and port 0 lets the system pick a free one -- what
a test needs to start a server and tell its client where it is:

```koloq no-check
var port : uint16 = server.bind("127.0.0.1:0")
io.println("listening port={port}")
server.serve()                    // blocking
```

A server given a socket already listening -- by its parent (`net.socket.Socket.from_inherited`)
or over a local socket (`recv_socket`, [81](81-net.socket.md)) -- serves on it with `adopt`,
TLS included when `enable_tls` was called; `serve` then accepts on it:

```koloq no-check
var listener : net.socket.Socket = net.socket.Socket.from_inherited(handle)
var port : uint16 = server.adopt(listener)
server.serve()
```

**Large request bodies and the heap.** The server serves each connection in an actor of its
own, whose heap is the program's `--heap-size` (`kqvm --heap-size`, `KOLOQ_VM_HEAP_SIZE`, or
`heap-size` in the package's `[package]`; 1 MiB by default), and it reads a request's whole
body there before the handler runs. A body near that size -- an upload of 1 MiB under the
default -- exhausts the connection's heap: the actor fails and the client gets no answer. A
server that accepts large bodies is run with a heap several times the largest body it accepts
(`kqvm --heap-size 64M server.kqx`, or `heap-size = "64M"`), and **bounds the body**:
`server.set_max_body(n)` answers `413 Payload Too Large` to a request whose `Content-Length` is
over `n` bytes, or whose chunks add up to more, before the rest is read, and closes the
connection; the handler does not run. There is no bound by default (`0`): the deployment sets
the heap, and the server the bound under it.

```koloq no-check
var server : net.http.Server = net.http.Server()
server.set_max_body(256 * 1024)     // 256 KiB: under the default heap of 1 MiB
```

**A large response is streamed.** A handler that gives its response a reader,
`resp.set_body_reader(source)`, has it sent as `Transfer-Encoding: chunked`: the server reads
`source` while it sends, one chunk per `read_raw` -- the bytes as they are, so a file or
binary data goes through unchanged -- and closes it at the end, or when the client goes away.
The body is never whole in the connection's heap and its length need not be known; a
`Content-Length` set on the response is dropped.

```koloq no-check
import io.file

fn download(req : net.http.Request) -> net.http.Response {
    var resp : net.http.Response = net.http.Response(200)
    resp.headers().set("Content-Type", "application/octet-stream")
    resp.set_body_reader(io.file.reader("export.bin"))     // any io.stream.Reader
    return resp
}
```

**A handler can take the connection over.** `server.upgrade(path, handler)` hands a `GET` on
`path` that asks `Connection: Upgrade` to `handler(req, conn)` with its connection: an
`Upgrade`, whose `reader()` gives what the client sends next (the bytes the server already
read first) and whose `writer()` writes back, with no HTTP framing. The handler answers the
request itself and keeps the connection until it returns; the server then closes it. A
request on the same path without the upgrade goes to the routes. A WebSocket is accepted
this way ([105](105-net.websocket.md)), so one server, one port, serves HTTP and WebSocket --
over TLS too: with `enable_tls` (80.4), `https://` and `wss://` share the port.

```koloq no-check
import net.websocket

fn chat(req : net.http.Request, conn : net.http.Upgrade) {
    var ws : net.websocket.WebSocket = net.websocket.WebSocket.accept(req, conn)
    ws.send_text("welcome")
    ws.close()
}

server.upgrade("/chat", chat)
```

## 80.4 HTTPS

The client follows `https://` URLs automatically (verified TLS, port 443). To
customise verification, hand it a [`net.tls`](104-net.tls.md) context:

```koloq
client.set_tls_context(net.tls.TlsContext.client_insecure())   // e.g. a self-signed dev server
```

The context is not copied with the client: a `TlsContext` is exclusive, and the client keeps
it in a `transient` attribute. **A copy of the client** -- `clone`, a client given to an
actor -- **starts with the secure default**: a copy of a client that trusted its own
certificate authority, or a self-signed server, fails the verification until it is given
its context again with `set_tls_context`. The security is not weakened; the copy is only
stricter.

The server terminates TLS when given a server context:

```koloq no-check
var ctx : net.tls.TlsContext = net.tls.TlsContext.server("server.crt", "server.key")
server.enable_tls(ctx)
server.listen("0.0.0.0:8443")
```

## 80.5 `multipart/form-data` (RFC 7578)

Build an upload body:

```koloq
var upload : net.http.Request = net.http.Request(net.http.Method.POST, net.url.parse("http://localhost:8080/photos"))
var jpeg_bytes : array<uint8, 0> = [255, 216, 255, 224]
var mp : net.http.MultipartBuilder = net.http.MultipartBuilder()
mp.add_field("title", "Vacation")
mp.add_file("photo", "beach.jpg", "image/jpeg", jpeg_bytes)
mp.apply_to(upload)       // sets Content-Type + body; then client.send(upload)
```

`mp.content_type()` (with its boundary) and `mp.body()` give the two apart, for a request
built another way.

Parse one on the server (here, the request just built):

```koloq
var form : net.http.MultipartForm = net.http.parse_multipart(upload)
io.println(form.field("title"))          // "Vacation" — text of a non-file part
var photo : struct net.http.FormPart = form.part("photo")   // .filename / .content_type / .data
io.println("{form.is_file("photo")}")    // true
```

```koloq no-check
export struct FormPart { name : string, filename : string, content_type : string, data : array<uint8, 0> }
// MultipartForm: parts() / names() / has(name) / field(name) / part(name) / is_file(name)
```

Text in a form is UTF-8, as browsers send it: the builder writes field values,
names and file names as UTF-8, and the parser decodes `field(name)`, `name` and
`filename` from UTF-8 — or from Latin-1 when the bytes are not valid UTF-8. A
file part's `data` is left as bytes.

## 80.6 Errors

Every failure — an invalid address, a connection error, a malformed HTTP message —
throws `HttpException` (extends `Exception`, see [`root`](48-root.md)). Two of its
subclasses say more: `RedirectRefusedException` (`from_url`, `to_url`), a redirect refused,
nothing sent to `to_url`; `BodyTooLargeException` (`limit`), a body over `set_max_body`.

## 80.7 Limitations

- **A request body is held in the connection's heap** (80.3): without `set_max_body`, a body
  near `--heap-size` ends the connection without an answer.
- **The server reads a request's whole body.** A request received chunked is decoded, held
  whole before the handler runs. A response is sent whole with `Content-Length`, or chunked
  from a reader (`Response.set_body_reader`): the handler returns before the body is sent,
  so the reader is what produces it. On the client, only a body given by `set_body_reader`
  is sent chunked. `send` treats a response with neither
  `Content-Length` nor `chunked` as empty; `send_streaming` reads it until the server
  closes.
- **The charset is not read.** Text is UTF-8 (`text()` falls back to one character per
  byte when the bytes are not UTF-8; a streaming reader throws); the `charset` of
  `Content-Type` is ignored.
- **`multipart/form-data` bodies are held in memory** (no streaming of parts to
  disk), and `parse_multipart` only understands that subtype.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/net_http/`](../demo/net_http/):
- [`main.kq`](../demo/net_http/src/main.kq)
- [`README.md`](../demo/net_http/README.md)

---

Continue to [`net.socket`](81-net.socket.md).
