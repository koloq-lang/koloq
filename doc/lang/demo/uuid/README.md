# Universally Unique Identifier Toolkit (`uuid`)

A comprehensive demonstration of Universally Unique Identifiers (UUID) in Koloq, showcasing cryptographically random UUID v4, time-ordered database-friendly UUID v7 (RFC 9562), deterministic namespace-based UUID v5 (RFC 4122), and 16-byte binary wire serialization.

## Features Covered

1. **UUID v4 (Random Primary Keys)**:
   - Generating high-entropy identifiers with `uuid.v4()`.
   - Inspecting version flags, nil checks, and uniqueness across invocations.
2. **UUID v7 (Time-Ordered Monotonic Keys)**:
   - Modern RFC 9562 UUID v7 generation (`uuid.v7()`).
   - Millisecond-precision timestamp prefixing for chronologically sorted keys.
   - Eliminating B-tree index fragmentation in database storage compared to random v4 IDs (`u7_a < u7_b`).
3. **UUID v5 (Deterministic Namespace Hashes)**:
   - Deriving stable reproducible UUIDs using the standard DNS namespace UUID and SHA-1 hashing (`uuid.v5(namespace, name)`).
   - Validating that identical names yield identical UUIDs, while distinct names yield distinct IDs.
4. **Nil UUID**:
   - Creating and checking the all-zeros sentinel UUID (`uuid.nil_uuid()`).
5. **Parsing & Case Normalization**:
   - Parsing RFC-4122 strings with `uuid.parse()` (handling uppercase and lowercase inputs, automatically normalizing to canonical lowercase).
6. **Binary 16-Byte Wire Serialization**:
   - Extracting raw byte payloads with `to_bytes()`.
   - Reconstructing typed instances with `from_bytes()`.
7. **Validation & Exception Handling**:
   - Catching malformed formats, wrong lengths, and invalid hexadecimal characters via `uuid.UuidException`.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p uuid_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

