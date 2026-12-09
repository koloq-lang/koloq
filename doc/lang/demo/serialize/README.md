# Koloq Standard Library Demo: `serialize`

This demonstration highlights the **`serialize`** standard library module in Koloq, providing native, self-describing binary serialization of complex Koloq object graphs with cyclic reference preservation, read back by names (a type may gain or lose fields between the program that writes and the one that reads).

---

## Features Covered

1. **Self-Describing Binary Serialization (`serialize.serialize<T>`)**:
   - Serializing nested structures, classes, and arrays into compact binary buffers.
   - Preserving shared references (aliasing) and circular object relationships (cycles) through an internal memo table.
2. **Binary Header Inspection**:
   - Checking stream format compatibility with `serialize.format_version(data)`.
   - Inspecting the root type's canonical name with `serialize.peek_type_name(data)` before deserializing.
3. **Type-Safe Deserialization (`serialize.deserialize<T>`)**:
   - Validating the binary header and format version, then matching each type and field by name.
   - Reconstructing the complete graph and restoring cyclic object references.
4. **Validation & Error Handling**:
   - Raising and catching `SerializeException` on truncated or corrupted byte streams, its message saying what is wrong.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p serialize_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

