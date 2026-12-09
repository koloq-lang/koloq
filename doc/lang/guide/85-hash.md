# 85. `hash`

`hash` computes fast, non-cryptographic fingerprints — `uint64` checksums for custom
hash tables, interop, and combining fields. It is **not** cryptographically secure (use
[`crypto`](86-crypto.md) for that) and is **not** what `collections.Set` and `OrderedMap`
use for their keys (they use the kernel's `hash()`, below).

```koloq
import hash
```

The default algorithm is **xxHash64** (byte-exact against the reference implementation,
for every input length and seed). **FNV-1a 64-bit** is also available for interop. Both
are exact and deterministic.

## 85.1 One-Shot Hashing

```koloq no-check
hash.of_string(value: string) -> uint64
hash.of_int(value: int64) -> uint64
hash.of_float(value: float64) -> uint64
hash.of_string_seeded(value: string, seed: uint64) -> uint64   // anti-HashDoS
hash.fnv1a_string(value: string) -> uint64                     // FNV-1a, for interop
hash.combine(a: uint64, b: uint64) -> uint64                   // fold two fingerprints together
```

A string's own `hash()` is another function: the hash of the kernel's `Hashable`
interface ([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)), which every
string holds (two equal strings give the same one), used by the keys of a set or a map.
This module adds no `hash()` method to `string`, and `s.hash()` is not
`hash.of_string(s)`. The kernel's hash is a key for a collection, not a fingerprint to
keep: it is **not guaranteed to stay the same from one version to the next**. For a
fingerprint that stays the same, write `hash.of_string(s)`:

```koloq
var greeting : string = "hello"
var built : string = "hel" + "lo"
io.println("{greeting.hash() == built.hash()}")   // true: equal strings, equal hashes
```

## 85.2 Incremental Hashing: `Hasher`

For hashing data that arrives in pieces, without concatenating it first:

```koloq
var h : hash.Hasher = hash.Hasher()               // or hash.Hasher.with_seed(seed)
h.write_string("hello")
h.write_string(", world")
io.println("{h.finish()}")
```

`finish()` does not consume the hasher — you can keep calling `write_string` and
`finish()` again to get the fingerprint of everything absorbed so far.

## 85.3 Error-Detection Checksums

For catching corruption in archives, network frames and storage — **CRC-32/IEEE**
(zip / gzip / PNG / Ethernet), **CRC-64/XZ** (the `.xz` container) and
**Adler-32** (zlib). These are for error detection, not fingerprinting (use the
`of_*` functions) and not security (use [`crypto`](86-crypto.md)).

```koloq no-check
hash.crc32(data: array<uint8>) -> uint32       // and crc64 -> uint64, adler32 -> uint32
hash.crc32_string(value: string) -> uint32       // over the string's UTF-8 bytes (and crc64_string, adler32_string)
hash.crc32_resume(data: array<uint8>, previous: uint32) -> uint32   // continue over another chunk (and crc64_resume, adler32_resume)
```

```koloq
var c : uint32 = hash.crc32_string("123456789")   // 3421780262 (0xCBF43926, the canonical CRC-32 check value)

// Streaming a large payload chunk by chunk:
var head : string = "12345"
var tail : string = "6789"
var chunk1 : array<uint8> = head.bytes()
var chunk2 : array<uint8> = tail.bytes()
var running : uint32 = hash.crc32(chunk1)
running = hash.crc32_resume(chunk2, running)       // same as crc32_string("123456789")
```


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/hash/`](../demo/hash/):
- [`main.kq`](../demo/hash/src/main.kq)
- [`README.md`](../demo/hash/README.md)

---

Continue to [`crypto`](86-crypto.md).
