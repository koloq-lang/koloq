# 87. `uuid`

`uuid` generates and manipulates UUIDs (RFC 4122/9562): random (v4), time-ordered (v7),
and name-based (v5).

```koloq
import uuid
```

## 87.1 Generating

```koloq no-check
uuid.v4() -> Uuid    // random
uuid.v7() -> Uuid    // time-ordered — sorts chronologically, better for DB primary keys
uuid.v5(namespace: Uuid, name: string) -> Uuid   // deterministic, derived from namespace+name
uuid.nil_uuid() -> Uuid   // the all-zero UUID
```

```koloq
var id : uuid.Uuid = uuid.v4()
io.println(id.to_string())   // random, e.g. 69dddad8-c7f9-42a4-8a05-0d7630ad01bf
```

`v5` needs a namespace UUID — there are no predefined RFC 4122 namespace constants (DNS,
URL, OID, X.500) in this module; parse one from its known string form yourself:

```koloq
var ns : uuid.Uuid = uuid.parse("6ba7b810-9dad-11d1-80b4-00c04fd430c8")   // RFC 4122's DNS namespace
var derived : uuid.Uuid = uuid.v5(ns, "example.com")
```

The name is hashed as its UTF-8 bytes (RFC 4122), so `v5` gives the same UUID as
other implementations for any name: `uuid.v5(ns, "é")` is
`ebfe0af8-3997-5ade-b634-ba92cf69f557`, as Python's `uuid.uuid5` gives.

A `Uuid` is `Printable`: `"{x}"` and `cast<string>(x)` write its canonical form, as
`to_string()` does, and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 87.2 `Uuid`

```koloq no-check
fn to_string() -> string          // canonical "xxxxxxxx-xxxx-..." form
fn to_bytes() -> array<uint8>     // 16 raw bytes
fn is_nil() -> bool
fn version() -> uint8             // 4, 5 or 7; 0 for the nil UUID
fn compare(other: Uuid) -> enum Ordering
```

`Uuid` implements `Comparable<Uuid>` and `Equatable<Uuid>`
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)) and overloads `==`, `<`, `>`
(byte-lexicographic ordering — a v7 UUID's
time-ordering is preserved by this comparison, from one millisecond to the next; two made
in the same millisecond come in random order):

```koloq
var id1 : uuid.Uuid = uuid.parse("018f0000-0000-7000-8000-000000000000")
var id2 : uuid.Uuid = uuid.parse("018f0000-0001-7000-8000-000000000000")
if id1 < id2 { io.println("id1 sorts first") }
```

A `Uuid` is not `Hashable`: a `collections.Set` or a map keyed by UUIDs holds their
`to_string()`.

## 87.3 Parsing

```koloq no-check
uuid.parse(s: string) -> Uuid            // throws UuidException on malformed input
uuid.from_bytes(bytes: array<uint8>) -> Uuid     // must be exactly 16 bytes
```


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/uuid/`](../demo/uuid/):
- [`main.kq`](../demo/uuid/src/main.kq)
- [`README.md`](../demo/uuid/README.md)

---

This closes Part XIX. Continue to Part XX, [`lang.actor`](88-lang.actor.md).
