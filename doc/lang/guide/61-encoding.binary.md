# 61. `encoding.binary`

`encoding.binary` provides endian-aware, bounds-checked binary packing and unpacking:
free functions for one-off reads/writes at a known offset, and `BinaryWriter`/
`BinaryReader` for sequential, cursor-based building/parsing of a byte buffer.

```koloq
import encoding.binary
```

Every multi-byte function takes an explicit `enum Endian { LITTLE, BIG }`. Out-of-range
access throws `BinaryException` (extends `Exception`, see [`root`](48-root.md)).

## 61.1 One-Off Reads and Writes

```koloq no-check
read_u8(buf, offset) -> uint8      // / read_i8, no endian parameter (single byte)
read_u16(buf, offset, endian) -> uint16   // / read_i16
read_u32(buf, offset, endian) -> uint32   // / read_i32
read_u64(buf, offset, endian) -> uint64   // / read_i64
read_f32(buf, offset, endian) -> float32  // / read_f64

write_u8(buf, offset, value)               // / write_i8
write_u16(buf, offset, value, endian)      // / write_i16, ..., write_f64
```

`buf` is an `array<uint8>` (a `var` parameter for the writes), `offset` a `uint64`, and
`endian` an `enum encoding.binary.Endian`.

```koloq
var buf : array<uint8, 0> = [0, 0, 0, 0]
encoding.binary.write_u32(buf, 0, 0x01020304, encoding.binary.Endian.BIG)
io.println("{encoding.binary.read_u32(buf, 0, encoding.binary.Endian.BIG):#x}")  // 0x1020304
```

## 61.2 `BinaryWriter` — Sequential Building

```koloq
var w : encoding.binary.BinaryWriter = encoding.binary.BinaryWriter.create(encoding.binary.Endian.LITTLE)
w.put_u8(1)
w.put_u32(1000)
w.put_bytes([0xAA, 0xBB])
io.println("len={w.len()}")    // len=7
```

`put_u8`/`put_i8`, `put_u16`/`put_i16`, `put_u32`/`put_i32`, `put_u64`/`put_i64`,
`put_f32`/`put_f64`, `put_bytes(data)`, `len() -> int32`, `bytes() -> array<uint8>`.

## 61.3 `BinaryReader` — Sequential Parsing

```koloq
var out : array<uint8, 0> = w.bytes()
var r : encoding.binary.BinaryReader = encoding.binary.BinaryReader.create(out, encoding.binary.Endian.LITTLE)
var tag : uint8 = r.get_u8()
var count : uint32 = r.get_u32()
var extra : array<uint8, 0> = r.get_bytes(2)
io.println("tag={tag} count={count} remaining={r.remaining()}")   // tag=1 count=1000 remaining=0
```

`get_u8`/`get_i8`, `get_u16`/`get_i16`, `get_u32`/`get_i32`, `get_u64`/`get_i64`,
`get_f32`/`get_f64`, `get_bytes(count: uint64) -> array<uint8>`, `remaining() -> int32`,
`position() -> uint64`, `seek(offset: uint64)`. Reading past the end throws
`BinaryException` rather than returning truncated or garbage data.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_binary/`](../demo/encoding_binary/):
- [`main.kq`](../demo/encoding_binary/src/main.kq)
- [`README.md`](../demo/encoding_binary/README.md)

---

Continue to [`encoding.codecs`](62-encoding.codecs.md).
