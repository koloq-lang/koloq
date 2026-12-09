# 62. `encoding.codecs`

`encoding.codecs` provides binary-to-text encodings: Base64, Base32 (both RFC
4648) and hexadecimal.

```koloq
import encoding.codecs
```

| Function | Description |
|---|---|
| `base64_encode(data: array<uint8>) -> string` | Standard Base64 (`+`/`/`, padded) |
| `base64_decode(text: string) -> array<uint8>` | Throws `EncodingException` on invalid input |
| `base64_encode_url(data, padding: bool=true) -> string` | URL-safe alphabet (`-`/`_`); padding optional |
| `base64_decode_url(text) -> array<uint8>` | |
| `base32_encode(data) -> string` / `base32_decode(text) -> array<uint8>` | Standard Base32 (`A-Z2-7`, `=` padded) |
| `base32hex_encode(data) -> string` / `base32hex_decode(text) -> array<uint8>` | Extended-hex alphabet (`0-9A-V`, RFC 4648 §7 — sorts in byte order; DNS NSEC3) |
| `hex_encode(data) -> string` | Lowercase hex |
| `hex_encode_upper(data) -> string` | Uppercase hex |
| `hex_decode(text) -> array<uint8>` | Accepts either case; throws `EncodingException` on a non-hex character or odd length |

```koloq
var data : array<uint8, 0> = [0xDE, 0xAD, 0xBE, 0xEF]
io.println(encoding.codecs.base64_encode(data))       // "3q2+7w=="
io.println(encoding.codecs.base32_encode(data))        // "32W353Y="
io.println(encoding.codecs.hex_encode(data))           // "deadbeef"

var back : array<uint8, 0> = encoding.codecs.hex_decode("DEADBEEF")

try {
    _ = encoding.codecs.base64_decode("not valid base64!!")
} catch (e: encoding.codecs.EncodingException) {
    io.println("invalid input")
}
```


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_codecs/`](../demo/encoding_codecs/):
- [`main.kq`](../demo/encoding_codecs/src/main.kq)
- [`README.md`](../demo/encoding_codecs/README.md)

---

Continue to [`encoding.csv`](63-encoding.csv.md).
