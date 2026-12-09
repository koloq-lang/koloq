# Koloq Standard Library Demo: `encoding.json`

This demonstration highlights the **`encoding.json`** standard library module in Koloq, implementing RFC 8259 JSON parsing, AST tree traversal, typed scalar accessors, programmatic tree assembly, and both compact and pretty-printed serialization.

---

## Features Covered

1. **RFC 8259 JSON Parsing (`encoding.json.parse`)**:
   - Parsing JSON numbers (distinguishing integers and floats), booleans, strings, arrays, and objects.
   - Preserving object key insertion order.
2. **AST Navigation & Type-Safe Accessors**:
   - Checking node types with `is_object()`, `is_array()`, `is_string()`, `is_int()`, `is_float()`, `is_bool()`, `is_null()`.
   - Accessing object fields via `v[key]` (or `.get(key)`) and checking key existence via `.has(key)`.
   - Indexing array elements with `v[index]` (or `.at(index)`) and retrieving element counts with `.len()`.
3. **Programmatic Tree Construction**:
   - Creating nodes via factory functions: `json_object()`, `json_array()`, `json_string()`, `json_int()`, `json_float()`, `json_bool()`.
   - Assembling structured payloads using `.set(key, val)` and `.push(val)`.
4. **Serialization**:
   - Compact output generation with `encoding.json.stringify()`.
   - Multi-line indented pretty-printing with `encoding.json.stringify_pretty(value, indent)`.
5. **String Escapes**:
   - `\uXXXX` decoded, a character outside the BMP from its surrogate pair (`\ud83d\ude00`).
   - Control characters serialized as `\t`, `\n`… or `\u00XX`, other characters as they are.
   - An escape RFC 8259 does not define refused with `JsonException`.
6. **Validation & Error Handling**:
   - Raising and catching `JsonException` on syntax errors or invalid node type casts.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_json_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

