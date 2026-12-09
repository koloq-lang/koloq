# 78. `net`

`net` provides transport-level networking — TCP connections, UDP datagrams, and DNS
resolution — as a pure-Koloq layer over the lower-level [`net.socket`](81-net.socket.md).
[`net.addr`](79-net.addr.md) provides the shared address types; for HTTP, see
[`net.http`](80-net.http.md).

```koloq
import net
```

Resolution and parsing (`resolve`, `parse_addr`, `host_to_ascii`) throw `NetException`
(extends `Exception`, see [`root`](48-root.md)); connecting, binding, reading and
writing throw [`net.socket.SocketException`](81-net.socket.md) -- a refused, unreachable
or timed-out connection, a bind error. A read or a write on a stream or a socket closed by `close()` throws
too, with a message that says so (`send failed: the socket is closed, or the connection was
lost`); a second `close()` does nothing. A stream is an exclusive class
([31.11](31-classes.md#3111-objects-never-copied-exclusive-class)): `clone` refuses it
(`KQC-E328`), and it is given by `mov`.

## 78.1 Resolving and Parsing Addresses

```koloq no-check
net.resolve(host: string) -> array<struct net.addr.IpAddr, 0>
net.parse_addr(s: string) -> struct net.addr.SocketAddr    // "host:port"
net.host_to_ascii(host: string) -> string                  // the name as it goes on the wire
```

`net.IpVersion`, `net.IpAddr`, `net.SocketAddr` and `net.Datagram` are aliases of the types
of [`net.addr`](79-net.addr.md): either name may be written.

A host name with characters beyond ASCII goes on the wire in its ASCII form.
`net.host_to_ascii` gives it: the name is put in normalization form C and in lowercase,
then each label beyond ASCII is written `xn--` and its Punycode. A name in ASCII, and an
IP address, are returned as written. `net.resolve`, [`net.dns`](106-net.dns.md), the TLS
handshake, and the `Host` header of the HTTP and WebSocket clients all use it, so a name
may be written either way.

```koloq
io.println(net.host_to_ascii("Bücher.example"))   // xn--bcher-kva.example
io.println(net.host_to_ascii("example.com"))      // example.com
```

**Limits.** This is the conversion step of IDNA, not the whole standard. It is not
checked that every character is one a domain name may hold, nor the rules for
right-to-left scripts, and the few letters the standard maps specially (`ß`, the final
sigma) are converted as they are. A name those rules forbid is converted like any other:
the DNS then answers that it does not exist. A label that is empty or longer than 63
characters once converted, or a name longer than 253, throws `NetException`.

## 78.2 TCP

```koloq
import time

// a server on a free port of this machine
var listener : net.TcpListener = net.TcpListener.bind(net.parse_addr("127.0.0.1:0"))

// a client connects to it (parse_addr takes a literal IP; resolve a name first)
var addr : struct net.addr.SocketAddr = net.parse_addr("127.0.0.1:{listener.local_port()}")
var conn : net.TcpStream = net.TcpStream.connect(addr, time.Duration.from_seconds(5))

var client : net.TcpStream = listener.accept()   // blocks until a connection arrives
var ping : string = "ping"
var sent : int32 = conn.write(ping.bytes())
var reply : array<uint8, 0> = client.read(4096)
io.println("{reply.len()} bytes")                // 4 bytes
conn.close()
client.close()
listener.close()
```

`TcpStream`: `read(max) -> array<uint8,0>`, `read_all()`, `write(data) -> int32`,
`set_timeout(d)`, `close()`, and `reader()`/`writer()` to adapt it to
[`io.stream`](68-io.md#682-streaming-io-iostream)'s `Reader`/`Writer` for interop with anything
that consumes those (e.g. [`io.stream.copy`](68-io.md#682-streaming-io-iostream)).

`local_port()` on a `TcpListener` or a `UdpSocket` gives the port it is bound to: bound
to port 0 (`"127.0.0.1:0"`), the one the system picked -- a free port for a test server.

`TcpListener.accept()` blocks for the next connection. Inside an actor, consume it
through `await`; to serve multiple clients concurrently, `spawn` an actor per accepted
connection (see [Part X](38-actors-overview.md)) rather than looping serially.

## 78.3 UDP

```koloq
var sock : net.UdpSocket = net.UdpSocket.bind(net.parse_addr("127.0.0.1:0"))
var dest : struct net.addr.SocketAddr = net.parse_addr("127.0.0.1:{sock.local_port()}")
var hi : string = "hi"
var n : int32 = sock.send_to(hi.bytes(), dest)                 // to itself
var dgram : struct net.addr.Datagram = sock.recv_from(4096)   // dgram.data, dgram.source
io.println("{dgram.data.len()} bytes")                         // 2 bytes
sock.close()
```

`TcpStream`, `TcpListener`, `UdpSocket`, `LocalStream` and `LocalListener` are `Closeable`: `using (conn = listener.accept()) {
… }` closes the connection when its block is left, however it is left
([37.12](37-exceptions.md#3712-closing-a-resource-with-using)).

## 78.4 Local Sockets

`LocalListener` and `LocalStream` are the local counterparts of `TcpListener` and `TcpStream`:
a path instead of an address and a port, and the peer's identity
([`net.socket`, 81.1](81-net.socket.md#811-local-sockets)).

```koloq no-check
var l : net.LocalListener = net.LocalListener.bind("/tmp/app.sock")
var conn : net.LocalStream = l.accept()                        // blocks for a client
var who : struct net.socket.PeerIdentity = conn.peer_identity()
// a client: var s : net.LocalStream = net.LocalStream.connect("/tmp/app.sock")
conn.close()
l.close()                                                      // removes the path
```

A `LocalStream` has `read(max)`, `write(data)`, `reader()`, `writer()` and `close()`, as a
`TcpStream` does, plus `peer_identity()` and `socket()` (the `net.socket.Socket` under it); a
`LocalListener` has `accept()`, `path()` and `close()`. The listener blocks for a client: an
actor serves it (the module's test shows both ends).


---

## Example Demonstrators

Complete, runnable demonstrator programs are available in:
- IPv4/IPv6 Addresses & Subnets: [`doc/lang/demo/net_addr/`](../demo/net_addr/) ([`main.kq`](../demo/net_addr/src/main.kq))
- TCP Streaming & UDP Sockets: [`doc/lang/demo/net_socket/`](../demo/net_socket/) ([`main.kq`](../demo/net_socket/src/main.kq))
- The links of a node: [`doc/lang/demo/net_link/`](../demo/net_link/) ([`main.kq`](../demo/net_link/src/main.kq)), with [`net.link`](141-net.link.md)

---

Continue to [`net.addr`](79-net.addr.md).
