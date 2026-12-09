# 79. `net.addr`

`net.addr` defines the address types shared across the `net.*` family — pure data, no
I/O and no natives. It exists as a small, dependency-free common base specifically to
avoid a `net` ↔ `net.socket` module cycle.

```koloq
import net.addr
```

```koloq no-check
export enum IpVersion { V4, V6 }

export struct IpAddr {
    text    : string,       // "127.0.0.1", "::1"
    version : enum IpVersion
}

export struct SocketAddr {
    ip   : struct IpAddr,
    port : uint16
}

export struct Datagram {
    data   : array<uint8, 0>,
    source : struct SocketAddr   // named `source`, not `from` — `from` is a reserved keyword
}
```

You rarely construct these directly — [`net`](78-net.md)'s `resolve`/`parse_addr`
produce `IpAddr`/`SocketAddr` values, and [`net.socket`](81-net.socket.md)'s
`recv_from` produces a `Datagram`.

```koloq
import io
import net

var addr : struct net.addr.SocketAddr = net.parse_addr("127.0.0.1:8080")
io.println("{addr.ip.text}:{addr.port}")
```

## 79.1 The families of an address

Four functions say where an address belongs, for IPv4 and IPv6; an IPv4 address written in
IPv6 (`::ffff:10.0.0.1`) is classed as itself, a zone (`fe80::1%eth0`) is ignored, and a text
that is no address belongs to none:

```koloq no-check
net.addr.is_loopback(ip: struct IpAddr) -> bool     // 127.0.0.0/8, ::1
net.addr.is_link_local(ip: struct IpAddr) -> bool   // 169.254.0.0/16 (the clouds' metadata), fe80::/10
net.addr.is_private(ip: struct IpAddr) -> bool      // 10/8, 172.16/12, 192.168/16, fc00::/7
net.addr.is_public(ip: struct IpAddr) -> bool       // routable on the Internet
```

`is_public` is the one a service that fetches what a user names asks before it connects
(with `net.http.Client.set_resolver`, [80](80-net.http.md)): it is false for the three
others, and for `100.64.0.0/10` (carriers' NAT), `0.0.0.0/8` and `::` (unspecified),
multicast, broadcast, the reserved and the documentation ranges; an IPv6 address is public
only in the global unicast range `2000::/3`, out of the IETF's `2001::/23` and of `2002::/16`.

```koloq
for var ip in net.resolve("localhost") {
    io.println("{ip.text}: public {net.addr.is_public(ip)}")
}
```


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/net_addr/`](../demo/net_addr/):
- [`main.kq`](../demo/net_addr/src/main.kq)
- [`README.md`](../demo/net_addr/README.md)

---

Continue to [`net.http`](80-net.http.md).
