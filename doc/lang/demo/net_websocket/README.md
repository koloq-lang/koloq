# Real-time WebSocket Protocol & Framing (`net.websocket`)

A comprehensive demonstration of RFC-6455 full-duplex WebSocket messaging in Koloq, showcasing background server actors, client upgrade handshakes, text/binary framing, control frames (ping/pong), and graceful close handshakes.

## Features Covered

1. **Concurrent Architecture**: Running a persistent `WebSocketServer` session within a background Koloq Actor (`WsEchoServer extends Actor`).
2. **Connection Handshake**: Establishing a bidirectional stream with `net.websocket.WebSocket.connect()` performing the HTTP 101 Switching Protocols negotiation.
3. **Message Types & Enums**: Inspecting `net.websocket.MessageKind` (`TEXT`, `BINARY`, `CLOSE`), `MAX_MESSAGE_SIZE` limits, and `struct Message`.
4. **Text Message Framing**:
   - Sending UTF-8 text messages (`send_text()`).
   - Receiving structured message packets (`receive()`) and verifying `MessageKind.TEXT`.
5. **Binary Frame Support**:
   - Transmitting raw byte arrays (`send_binary()`).
   - Receiving binary echoes and decoding byte representations with `encoding.codecs`.
6. **Control Frames (Ping / Pong)**: Emitting connection heartbeat ping frames (`send_ping()`), handled automatically by the RFC-6455 state machine.
7. **Clean Close Handshake**: Terminating sessions cleanly with status code 1000 (`close_with()`) and verifying connection teardown (`is_open()`).

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_websocket_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

