# 81. `net.socket`

`net.socket` is a low-level layer close to the BSD sockets API — families, types, and
the `Socket` descriptor. **[`net`](78-net.md) is built on top of it** and is the
ergonomic API most programs should reach for first (`TcpStream`, `TcpListener`,
`UdpSocket`). Use `net.socket` directly only when you need something `net` doesn't
expose (raw socket options, a protocol other than TCP/UDP framed the way `net` frames
it, ...).

```koloq
import net.socket
```

```koloq
export enum AddressFamily { INET, INET6, LOCAL }
export enum SocketType { STREAM, DGRAM }
```

A client (it needs a server listening on that port):

```koloq no-check
import net

var addr : struct net.addr.SocketAddr = net.parse_addr("127.0.0.1:8080")
var request : string = "hello"

var s : net.socket.Socket = net.socket.Socket.create(net.socket.AddressFamily.INET, net.socket.SocketType.STREAM)
s.connect(addr)
_ = s.send(request.bytes())   // send gives the count of bytes sent
var data : array<uint8, 0> = s.recv(4096)
s.close()
```

| Method | Description |
|---|---|
| `Socket.create(family, sock_type) -> Socket` | |
| `bind(addr)` / `listen(backlog)` / `listen_on(addr, backlog)` | Server side |
| `peer_addr() -> struct net.addr.SocketAddr` | The connected peer's IP and port (`getpeername`), §81.5 |
| `local_port() -> uint16` | The port the socket is bound to (`getsockname`): after a bind to port 0, the one the system picked; `SocketException` when unbound |
| `accept() -> Socket` | Blocking; on a non-blocking listener, see §81.3 |
| `connect(addr)` | Client side |
| `send(data) -> int32` / `recv(max) -> array<uint8,0>` | Connected (TCP-style) I/O |
| `peek(max) -> array<uint8>` | The bytes waiting, left for the next `recv` (§81.4) |
| `send_to(data, addr) -> int32` / `recv_from(max) -> struct net.addr.Datagram` | Connectionless (UDP-style) I/O |
| `send_string(s) -> int32` / `recv_string(max) -> string` | Text convenience — see §81.2 |
| `set_option(level, option, value)` | Raw `setsockopt` — no `SOL_SOCKET`/`SO_*` constants are predefined; supply the numeric values yourself |
| `set_blocking(blocking: bool)` / `set_timeout(d)` | Non-blocking mode: §81.3 |
| `would_block() -> bool` | Whether the last `accept`, `send`, `recv`, `peek`, `send_to` or `recv_from` of a non-blocking socket would have waited (§81.3) |
| `close()` | |
| `raw() -> RawSocket` | The underlying native file descriptor, wrapped: an exclusive object (never copied, given by `mov`), which [`net.link.adopt_local`](141-net.link.md) takes; `value()` gives the descriptor as an `int64` |
| `reader() -> io.stream.Reader` / `writer() -> io.stream.Writer` | Adapt to [`io.stream`](68-io.md#682-streaming-io-iostream) |

`SocketException` (extends `Exception`, see [`root`](48-root.md)) signals any socket
error. Its `message` says what failed, then [the system's cause](48-root.md#the-systems-cause) when the system gave one
(`the connection failed: connection refused (ECONNREFUSED)`), else what it may have been
(`send failed: the socket is closed, or the connection was lost`).

## 81.1 Local Sockets

A `LOCAL` socket joins two programs of the same machine through a path instead of an address
and a port (`AF_UNIX`). The system says who is at the other end, which replaces a certificate
between programs of one machine; and a socket can be left to a child, or passed to a process
already running, while it stays open in this one.

| Method | Description |
|---|---|
| `bind_path(path)` / `connect_path(path)` | The server's side and the client's; the path has at most 103 bytes and must not exist before `bind_path` |
| `peer_identity() -> struct PeerIdentity` | `user_id` (a number on POSIX, a SID on Windows: to compare, never to read) and `process_id` of a connected local socket |
| `inheritable(on)` | Whether the processes this program starts from now on get the socket |
| `handle_for_child() -> string` | What the child is given (an argument, a variable) to take the socket |
| `Socket.from_inherited(handle) -> Socket` | In the child: the socket its parent gave |
| `send_socket(s)` / `recv_socket() -> Socket` | Pass a socket to the process at the other end of a connected local socket, and receive one |

```koloq
import io
import fs
import fs.temp
import sys

fn same_process() -> bool {
    var path : string = fs.temp.temp_dir() + "/kq_guide_{sys.process_id()}.sock"
    var srv : net.socket.Socket = net.socket.Socket.create(net.socket.AddressFamily.LOCAL, net.socket.SocketType.STREAM)
    srv.bind_path(path)
    srv.listen(4)
    var cli : net.socket.Socket = net.socket.Socket.create(net.socket.AddressFamily.LOCAL, net.socket.SocketType.STREAM)
    cli.connect_path(path)
    var conn : net.socket.Socket = srv.accept()
    var peer : struct net.socket.PeerIdentity = conn.peer_identity()
    cli.close()
    conn.close()
    srv.close()
    fs.remove(path)
    return peer.process_id == sys.process_id()
}

io.println("{same_process()}")   // true: the client is this program
```

Leaving a listening socket to a child (it needs a second process, so it is not run here):

```koloq no-check
srv.inheritable(true)
var cmd : process.Command = process.Command.create("kqvm")
_ = cmd.arg("child.kqx")
_ = cmd.arg(srv.handle_for_child())
var child : process.Child = cmd.start()
srv.inheritable(false)                     // the children started later do not get it
srv.close()                                // the child's copy stays open
// in the child: var s = net.socket.Socket.from_inherited(os.args()[1])
```

A socket passed or left this way **stays open here**: closing it in this program does not close
the other process's. On Windows a socket is passed as the system's description of it
(`WSADuplicateSocket`), on POSIX as the descriptor itself (`SCM_RIGHTS`): the same methods on
every system.

**What a system does not give** -- each is a `SocketException`, its message saying so:
- `peer_identity` on a socket that is not `LOCAL`: a TCP peer has no such identity;
- `peer_identity` once the peer has closed its end, on macOS (`ENOTCONN`): read it when the
  connection is accepted;
- on Windows, a `LOCAL` socket is a stream only (Windows 10 1803 and after);
- a path longer than 103 bytes (macOS holds 104 with the end, Linux 108);
- `bind_path` on a path that exists: remove the file an earlier server left.

A `Socket` is `Closeable`: `using` closes it when its block is left, however it is left
([37.12](37-exceptions.md#3712-closing-a-resource-with-using)). It is an exclusive class
([31.11](31-classes.md#3111-objects-never-copied-exclusive-class)): never copied, given to an
actor by `mov`.

## 81.2 Limitations

- **Text is UTF-8.** `send_string`, `recv_string` and the stream reader and writer
  (`reader()`, `writer()`) encode and decode UTF-8, as `net.tls` does. A read that ends
  inside a character reads the 1 to 3 bytes that complete it, so `recv_string(max)` may
  return up to 3 bytes more than `max`; bytes that are not UTF-8 are decoded one
  character per byte. For binary data, use the raw `send`/`recv` (on `array<uint8, 0>`).

## 81.3 Non-blocking sockets

A blocking call that has to wait does not hold its actor's worker: the actor is suspended
until the socket is ready, and one thread of the VM waits for the sockets of every actor (on
Linux, macOS and the BSDs; on Windows a waiting call still holds a thread of its own until it
ends). A server can keep thousands of idle connections, an actor each, on a handful of
threads. The root program, outside any actor, waits in its own thread.

Non-blocking mode is for one actor that serves many connections from a single loop.
`set_blocking(false)` makes a socket non-blocking: its `accept`, `send`, `recv`, `peek`,
`send_to` and `recv_from` never wait, and one that would have waited says it
through `would_block()` -- never through an exception for the wait itself:

- `recv(max)`, `peek(max)` and `recv_from(max)` give `[]` with `would_block()` true when nothing is there;
  `[]` with `would_block()` false stays the end of the stream.
- `send(data)` and `send_to(data, addr)` give the count of bytes that left, `0` with
  `would_block()` true when none could.
- `accept()` on a non-blocking listener with no connection waiting throws
  `SocketException` (`accept: no connection is waiting`) with `would_block()` true. The
  connection it returns is blocking, whatever the listener: make it non-blocking yourself.
- `recv_string` and the stream reader and writer assume the wait (a character cut by a read
  is completed at once; a stream's empty read is its end) and throw `SocketException` on a
  non-blocking socket: use `recv` (decoding the bytes yourself) and `send`.

The mode is read at each call, so a socket may switch for one transfer and back. A
[`net.tls`](104-net.tls.md#1047-non-blocking-sessions) session over the socket follows its mode.

A server's loop that accepts and reads without waiting (it needs clients, so it is not run
here):

```koloq no-check
listener.set_blocking(false)
while serving {
    try {
        var conn : net.socket.Socket = listener.accept()
        conn.set_blocking(false)
        conns.append(conn)
    } catch (e : net.socket.SocketException) {
        if not listener.would_block() {
            throw e
        }
    }
    for var conn in conns {
        var got : array<uint8> = conn.recv(4096)
        // got: what is there; [] and conn.would_block(): nothing yet; [] alone: the peer closed
    }
}
```


## 81.4 Looking without taking: `peek`

`peek(max)` reads the bytes waiting on the socket without taking them (`recv` with
`MSG_PEEK`): the next `recv` gives them again. A server reads a protocol's first bytes this
way to choose who handles the connection, then hands it over untouched. Like `recv`, it waits
on a blocking socket, gives what has arrived (at most `max`, possibly fewer) and `[]` at the
end of the stream; on a non-blocking socket, `[]` with `would_block()` true when nothing is
there (§81.3). On a datagram socket it gives the start of the next datagram, which stays queued
whole: the next `recv` gives all of it. A closed socket throws `SocketException`
(`peek failed: ...`).

A server that tells a TLS client from a plain one by its first byte (`0x16` opens a TLS
handshake); it needs a client, so it is not run here:

```koloq no-check
var conn : net.socket.Socket = listener.accept()
var first : array<uint8> = conn.peek(1)
if first.len() == 1 and first[0] == cast<uint8>(0x16) {
    // a TLS handshake: give the connection, its bytes untouched, to the TLS side
} else {
    var line : array<uint8> = conn.recv(4096)   // the same bytes peek saw, and what follows
}
```

## 81.5 The peer's address: `peer_addr`

`peer_addr()` gives the IP and port of the peer a socket is connected to (`getpeername`): on
an accepted connection, the client; on a client, the server; on a datagram socket given a
destination by `connect`, that destination. It never waits. An IPv6 address comes without
brackets or zone, as `V6`. An IPv6 socket that accepted an IPv4 client gives its mapped
form, `::ffff:192.0.2.1`, still `V6` -- whether such a socket takes IPv4 clients at all
depends on the system (`IPV6_V6ONLY`: off by default on Linux and macOS, on by default on
Windows; `set_option` changes it). A socket connected to nobody (a listener, a fresh socket)
or closed throws `SocketException` (`the peer's address cannot be read: ...`); a `LOCAL`
socket throws too, since it has no IP address -- `peer_identity()` (§81.1) says who is at
the other end. [`net.tls`](104-net.tls.md#1043-tlssocket) gives the same from a session.

```koloq
import net.addr

var any : struct net.addr.SocketAddr = {
    ip: { text: "127.0.0.1", version: enum net.addr.IpVersion.V4 },
    port: cast<uint16>(0)
}
var listener : net.socket.Socket = net.socket.Socket.create(net.socket.AddressFamily.INET, net.socket.SocketType.STREAM)
listener.bind(any)
listener.listen(1)
var to : struct net.addr.SocketAddr = { ip: any.ip, port: listener.local_port() }
var client : net.socket.Socket = net.socket.Socket.create(net.socket.AddressFamily.INET, net.socket.SocketType.STREAM)
client.connect(to)
var conn : net.socket.Socket = listener.accept()
var who : struct net.addr.SocketAddr = conn.peer_addr()
io.println(who.ip.text)                          // prints 127.0.0.1
io.println("{who.port == client.local_port()}")  // prints true
conn.close()
client.close()
listener.close()
```

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/net_socket/`](../demo/net_socket/):
- [`main.kq`](../demo/net_socket/src/main.kq)
- [`README.md`](../demo/net_socket/README.md)

---

Continue to [`net.url`](82-net.url.md).
