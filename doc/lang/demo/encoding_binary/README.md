# Koloq Standard Library Demo: `encoding.binary`

This demonstration highlights the **`encoding.binary`** standard library module in Koloq, providing low-level binary packing and unpacking with strict endianness control and bounds safety.

---

## Features Covered

1. **Structured Packet Assembly (`BinaryWriter`)**:
   - Constructing packets with explicit byte order (`enum Endian.BIG`).
   - Packing variable width primitive integers (`put_u8`, `put_u16`, `put_u32`, `put_u64`, `put_i32`).
   - Extracting packed bytes via `.bytes()` and checking buffer size with `.len()`.
2. **TLV (Type-Length-Value) Protocol Simulation**:
   - Defining header magics, protocol versions, and status flags.
   - Appending typed telemetry records with fixed-width tags and lengths.
3. **Structured Deserialization (`BinaryReader`)**:
   - Sequential decoding from raw byte buffers (`get_u8`, `get_u16`, `get_u32`, `get_u64`, `get_i32`).
   - Position tracking and unread byte verification (`remaining()`, `position()`).

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_binary_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

