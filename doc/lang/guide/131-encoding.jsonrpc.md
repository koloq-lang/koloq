# 131. `encoding.jsonrpc`

`encoding.jsonrpc` builds and reads **JSON-RPC 2.0** messages — requests, notifications,
responses and errors, as the [specification](https://www.jsonrpc.org/specification)
defines them — and their batches. It is what a server or a client of the Model Context
Protocol (MCP) exchanges. Extends `encoding`.

```koloq
import encoding.jsonrpc
```

Pure Koloq over [`encoding.json`](65-encoding.json.md) — no natives, and **no
transport**: a message becomes text with `stringify` and comes back with `parse`; how
the text travels (a line on stdin, an HTTP body, a WebSocket frame) is your business.

## 131.1 `Message`

A message is one of four kinds. An `id` is a string, a number or `null`, kept as a
`JsonValue`; a message without an `id` member is a notification.

```koloq no-check
export enum MessageKind { REQUEST, NOTIFICATION, RESPONSE, ERROR }

export class Message {
    fn kind() -> enum MessageKind
    fn is_request() -> bool
    fn is_notification() -> bool
    fn is_response() -> bool
    fn is_error() -> bool
    fn id() -> encoding.json.JsonValue           // null for a notification
    fn method() -> string                        // request, notification; "" otherwise
    fn params() -> encoding.json.JsonValue       // null when absent
    fn result() -> encoding.json.JsonValue       // response; null otherwise
    fn error_code() -> int32                     // error; 0 otherwise
    fn error_message() -> string                 // error; "" otherwise
    fn error_data() -> encoding.json.JsonValue   // error; null when absent
    fn to_json() -> encoding.json.JsonValue      // the object, "jsonrpc": "2.0" first
}
```

## 131.2 Building

```koloq no-check
encoding.jsonrpc.request(id: JsonValue, method: string, params: JsonValue) -> Message
encoding.jsonrpc.request(id: JsonValue, method: string) -> Message
encoding.jsonrpc.notification(method: string, params: JsonValue) -> Message
encoding.jsonrpc.notification(method: string) -> Message
encoding.jsonrpc.response(id: JsonValue, result: JsonValue) -> Message
encoding.jsonrpc.error(id: JsonValue, code: int32, message: string) -> Message
encoding.jsonrpc.error(id: JsonValue, code: int32, message: string, data: JsonValue) -> Message
```

`params` is an object or an array. The error codes of the specification are constants,
and `error_message(code)` gives their standard text:

| constant | code | text |
|---|---|---|
| `PARSE_ERROR` | `-32700` | `Parse error` |
| `INVALID_REQUEST` | `-32600` | `Invalid Request` |
| `METHOD_NOT_FOUND` | `-32601` | `Method not found` |
| `INVALID_PARAMS` | `-32602` | `Invalid params` |
| `INTERNAL_ERROR` | `-32603` | `Internal error` |
| — | `-32099..-32000` | `Server error` (a server's own) |

## 131.3 Text

```koloq no-check
encoding.jsonrpc.stringify(m: Message) -> string                 // one line, no raw line end
encoding.jsonrpc.stringify_batch(batch: array<Message>) -> string
encoding.jsonrpc.parse(text: string) -> Message                  // one message
encoding.jsonrpc.parse_batch(text: string) -> array<Message>     // an array, or one message as a batch of one
encoding.jsonrpc.from_json(o: JsonValue) -> Message
```

A server over stdin/stdout, the MCP way (one message per line, logs on stderr):

```koloq
import io
import encoding.json
import encoding.jsonrpc

fn main() {
    var line : string = io.read_line()
    while line != "" {
        var reply : encoding.jsonrpc.Message = encoding.jsonrpc.notification("")
        var answer : bool = true
        try {
            var m : encoding.jsonrpc.Message = encoding.jsonrpc.parse(line)
            if m.is_notification() {
                answer = false                                   // nothing goes back
            } else if m.method() == "ping" {
                reply = encoding.jsonrpc.response(m.id(), encoding.json.json_object())
            } else {
                reply = encoding.jsonrpc.error(m.id(), encoding.jsonrpc.METHOD_NOT_FOUND,
                                               encoding.jsonrpc.error_message(encoding.jsonrpc.METHOD_NOT_FOUND))
            }
        } catch (e : encoding.jsonrpc.JsonRpcException) {
            reply = encoding.jsonrpc.error(encoding.json.json_null(), e.code(), e.to_string())
        }
        if answer {
            io.println(encoding.jsonrpc.stringify(reply))
            io.flush()
        }
        line = io.read_line()
    }
}
```

Where the messages travel is a `Transport`, one message per line: what [`mcp`](134-mcp.md)
and [`ai.acp`](135-ai.acp.md) speak through. A class implements it, or extends
`TransportBase` (no message, nothing written, always ready, nothing to close) and gives
the methods it can:

```koloq no-check
export interface Transport extends root.Closeable {
    fn read_message() var -> string             // the next message; "" when the other side has ended
    fn write_message(message : string) var      // one message, without a line end
    fn ready(timeout_ms : int64) var -> bool    // true when read_message returns at once
    fn close() var                              // idempotent
}
export class TransportBase implements Transport
```

A `Transport` is `Closeable`: `using` closes it when its block is left, however it is left
([37.12](37-exceptions.md#3712-closing-a-resource-with-using)).

## 131.4 Errors

`parse`, `parse_batch` and `from_json` throw `JsonRpcException`; `code()` is the code
the server answers with: `PARSE_ERROR` when the text is not JSON, `INVALID_REQUEST`
when the JSON is not a message (no `"jsonrpc": "2.0"`, an `id` of the wrong type, a
`method` that is not a string, `params` that are neither an object nor an array, a
response with both or neither of `result` and `error`, an error without an integer
`code` and a string `message`, an empty batch). `to_string()` says what is wrong.
`JsonRpcException(code, message)` builds one.

---

Continue to [`net.sse`](132-net.sse.md).
