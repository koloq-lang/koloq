# Network Address & CIDR Subnet Calculator (`net.addr` & `net`)

A comprehensive demonstration of Koloq's network addressing primitives, endpoint parsers, and a pure-Koloq CIDR subnet calculation engine.

## Features Covered

1. **IP Address Primitives**: Representing IPv4 and IPv6 addresses with `net.addr.IpAddr` and `net.addr.IpVersion`.
2. **Socket Endpoints**: Parsing `host:port` string representations (`10.0.0.1:8080`, `[2001:db8::1]:9443`) into typed `net.addr.SocketAddr` with `net.parse_addr()`.
3. **CIDR Subnet Calculator**:
   - Dotted-decimal IPv4 to 32-bit unsigned integer conversions (`parse_ipv4_int`, `ipv4_int_to_str`).
   - Bitwise mask generation from prefix length (`cidr_to_mask`).
   - Computing Network ID, Broadcast Address, Usable Host IP range, and host capacities.
4. **Subnet Containment Testing**: Verifying whether arbitrary IP addresses reside within a target subnet block.
5. **Datagram Packaging**: Constructing UDP `net.addr.Datagram` containers with byte payloads and source endpoint headers.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_addr_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

