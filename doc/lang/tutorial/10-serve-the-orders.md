# 10. Serve the orders

The shop's website wants the catalog. You give `shop` an HTTP server that answers it in
JSON, a client that asks it, and a test that starts the one and runs the other.

## The answers

A handler takes a `net.http.Request` and returns a `net.http.Response`. Create
`src/web/web.kq`, the module `shop.web`:

```koloq from=shop/10/src/web/web.kq#module
/# The shop on the web: a server that answers with the catalog, and a client that asks it. #/
module shop.web

import io
import encoding.json
import net.http
import net.url
import shop.catalog as cat
```

The catalog becomes a JSON array, built node by node:

```koloq from=shop/10/src/web/web.kq#catalog_json
/# The catalog as JSON: an array of products, each with its code, name and price in cents. #/
export fn catalog_json(catalog : cat.Catalog) -> string {
    var products = encoding.json.json_array()
    for var code in catalog.codes() {
        val product = catalog.find(code)
        var item = encoding.json.json_object()
        item["code"] = encoding.json.json_string(code)
        item["name"] = encoding.json.json_string(product.name)
        item["price"] = encoding.json.json_int(product.unit_price())
        products.push(item)
    }
    return encoding.json.stringify(products)
}
```

An answer has a status, headers and a body:

```koloq from=shop/10/src/web/web.kq#respond
// An answer of status 200: `body`, of the content type `kind`.
fn respond(kind : string, body : string) -> net.http.Response {
    var resp = net.http.Response(200)
    resp.headers().set("Content-Type", kind)
    resp.set_body(body.bytes())
    return resp
}
```

## The server, in an actor

A server **binds** a port, then **serves**: it waits for connections and answers them until
the program ends. Each connection is served in an actor of its own, so a slow client does
not hold the others. The server itself runs in an actor too, so that whoever starts it can
go on:

```koloq from=shop/10/src/web/web.kq#server
/# The shop's web server, in an actor of its own: it binds, then serves until the program ends. #/
export actor class WebServer extends Actor {
    private var server : net.http.Server = net.http.Server()

    /#
    Takes the routes and binds 127.0.0.1: `GET /catalog` answers the catalog in JSON,
    `GET /health` answers `OK`, anything else 404.
    @param catalog  The catalog, in JSON.
    @param port     The port; 0 lets the system choose one.
    @returns        The port bound.
    #/
    fn bind(catalog : string, port : uint16) var -> uint16 {
        self.server.route(net.http.Method.GET, "/catalog", | req : net.http.Request | -> net.http.Response {
            respond("application/json", catalog) })
        self.server.route(net.http.Method.GET, "/health", | req : net.http.Request | -> net.http.Response {
            respond("text/plain", "OK") })
        self.server.fallback(| req : net.http.Request | -> net.http.Response { net.http.Response(404) })
        return self.server.bind("127.0.0.1:{port}")
    }

    /# Serves, until the program ends. #/
    fn run() var { self.server.serve() }
}
```

`route` ties a method and a path to a handler, here a lambda; `fallback` answers everything
else. The handler of `/catalog` captures `catalog`, the JSON text computed once: each
connection's actor gets its own copy of the handlers, and of what they captured. Binding
port 0 lets the system pick a free port, which `bind` returns. The command `shop serve
<port>` starts it and says on which port it listens:

```koloq from=shop/10/src/web/web.kq#serve
/#
Serves the catalog until the program is stopped, and says on which port.
@param catalog  The products.
@param port     The port; 0 lets the system choose one.
#/
export fn serve(catalog : cat.Catalog, port : uint16) {
    val web = spawn<WebServer>()
    val bound = await web.bind(catalog_json(catalog), port)
    io.println("listening port={bound}")
    io.flush()
    web.run()
}
```

`io.flush()` writes out at once what was printed: a program that waits afterwards would
otherwise keep the line to itself.

## The client

```koloq from=shop/10/src/web/web.kq#fetch
/#
Asks a server of the shop for a path.
@param port  The server's port, on 127.0.0.1.
@param path  The path: `/catalog`, `/health`.
@returns     The answer's status and body.
#/
export fn fetch(port : uint16, path : string) -> tuple<int32, string> {
    var client = net.http.Client()
    val resp = client.get(net.url.parse("http://127.0.0.1:{port}{path}"))
    return (resp.status(), resp.text())
}
```

`net.http.Client` sends requests; `get` returns the response, its `status()` and its
`text()`. The command `shop fetch <port> <path>` prints the body.

In a terminal, start the server:

```sh
koloq run -- serve 8080
```

```text
listening port=8080
```

In another, ask it:

```sh
koloq run -- fetch 8080 /health
koloq run -- fetch 8080 /catalog
```

```text
OK
[{"code":"bulb","name":"LED bulb","price":500},{"code":"cable","name":"Extension cable","price":990},…]
```

A browser on `http://127.0.0.1:8080/catalog` shows the same. Stop the server with Ctrl-C.

## Test the server

A test starts the server on a free port, asks it, and checks the answers:

```koloq from=shop/10/tests/web.kq#test
fn test_health() {
    val web = spawn<shop.web.WebServer>()
    val catalog = cat.load(resources.read_text("shop", "catalog.json"))
    val port = await web.bind(shop.web.catalog_json(catalog), 0)
    web.run()
    val (status, body) = shop.web.fetch(port, "/health")
    test.assert_eq<int32>(status, 200)
    test.assert_eq<string>(body, "OK")
    val (_, products) = shop.web.fetch(port, "/catalog")
    test.assert_true(products.contains("\"code\":\"lamp\""))
    val (missing, _) = shop.web.fetch(port, "/nothing")
    test.assert_eq<int32>(missing, 404)
}
```

The server serves until the program ends, so the test program ends itself once its report
is written:

```koloq from=shop/10/tests/web.kq#main
fn main() -> int32 {
    var runner : test.TestRunner = test.TestRunner()
    runner.add("health", test_health)
    val status = runner.run_and_report()
    // the server serves until the program ends: end it
    os.exit(status)
    return status
}
```

```sh
koloq test web
```

```text
test web ... ok
koloq test: 1 passed, 0 failed (test programs and doc examples)
```

## What you learned

- `net.http.Server` ties routes to handlers, binds a port and serves; each connection runs
  in an actor of its own.
- `net.http.Client` asks a server; a response has a status and a body.
- `encoding.json` builds JSON as well as it reads it.
- A test can start a server on a free port and be its client.

**Read next**: [`net.http`](../guide/80-net.http.md), [`encoding.json`](../guide/65-encoding.json.md),
[the `test` module](../guide/95-test.md).
Next step: [11. Where does the time go](11-where-does-the-time-go.md).
