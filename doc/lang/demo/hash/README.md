# Fast Non-Cryptographic Hashing & Checksums (`hash`)

A comprehensive demonstration of Koloq's fast non-cryptographic 64-bit hashing algorithms (xxHash64 and FNV-1a) and cyclic error-detection checksums (CRC-32, CRC-64, Adler-32).

## Features Covered

1. **64-bit Fast Fingerprints**:
   - `hash.of_string()` (xxHash64), which `string.hash()` (the kernel's collection hash) is not.
   - `hash.fnv1a_string()`.
   - Seeded hashing with `hash.of_string_seeded()`.
2. **Integer Hashing & Combination**:
   - Primitive 64-bit integer hashing (`hash.of_int`).
   - Order-sensitive non-commutative hash combination (`hash.combine()`).
3. **Incremental Streaming Hasher**:
   - Feeding arbitrary data chunks into `hash.Hasher` (`write_string`).
   - Finalizing digest with `.finish()`.
4. **Cyclic Redundancy & Error Checksums**:
   - IEEE 802.3 CRC-32 validated against standard test vectors (`"123456789"` -> `0xCBF43926`).
   - 64-bit ECMA/XZ CRC-64 (`hash.crc64()`).
   - Adler-32 checksums (`hash.adler32()`).
5. **Resumable Chunked Stream Verification**:
   - Calculating checksums across fragmented incoming buffers with `crc32_resume()`, `crc64_resume()`, and `adler32_resume()`.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p hash_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

