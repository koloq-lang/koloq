# TCP & UDP Socket Networking (`net` & `net.socket`)

A comprehensive demonstration of connection-oriented TCP streaming and connectionless UDP datagram networking in Koloq.

## Features Covered

1. **TCP Server Lifecycle**: Binding a listener with `net.TcpListener.bind()` and accepting incoming client connections via `accept()`.
2. **TCP Client Connection**: Establishing stream connections with `net.TcpStream.connect()` with explicit connection timeouts (`time.Duration`).
3. **Full-Duplex Stream I/O**: Exchanging typed byte messages across stream endpoints (`write()`, `read()`), text string conversion, and graceful socket shutdown.
4. **UDP Datagram Networking**:
   - Binding local UDP endpoints with `net.UdpSocket.bind()`.
   - Sending datagram packets to specific destination addresses via `send_to()`.
   - Receiving datagrams with `recv_from()`, extracting both data payload and sender endpoint information (`net.addr.Datagram`).
   - Responding to detected sender addresses (discovery/beacon pattern).

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_socket_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

