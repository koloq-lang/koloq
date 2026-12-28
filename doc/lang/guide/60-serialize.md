# 60. `serialize`

`serialize` provides **native serialization of Koloq objects**: turn any value —
`struct`, `tuple`, `enum`, `variant`, `class` (including polymorphic instances), `array`,
`map`, nested combinations of these — into a compact binary buffer, and reconstruct it
identically.
The format is driven automatically by the value's RTTI metadata (field names, types,
offsets); you never describe the layout yourself. Inspired by Python's `pickle`, Go's
`encoding/gob`, and Rust's `serde` + `bincode`.

```koloq
import serialize
```

> **This format is internal to Koloq, not an interchange format.** It is for
> transporting or storing Koloq values *between Koloq programs* (a disk cache, IPC, a
> message queue, a state snapshot) — on the same machine or another, on either VM — not
> for talking to anything outside the ecosystem.
> For that, use [`encoding.json`](65-encoding.json.md) or
> [`encoding.binary`](61-encoding.binary.md).

## 60.1 Serializing and Deserializing

```koloq no-check
serialize<T>(value: T) -> array<uint8>
deserialize<T>(data: array<uint8>) -> T
```

```koloq
class Item {
    var v : int32
    fn init(v: int32) { self.v = v }
}

var original : Item = Item(42)
var blob : array<uint8> = serialize.serialize<Item>(original)
var restored : Item = serialize.deserialize<Item>(blob)
io.println("{restored.v}")   // 42
```

`deserialize<T>` checks the stream's header (magic, format version) and that its root is a
`T`, then reads the value **by names**: each type the stream holds is matched with the
reading program's type of the same name, field by field (section 60.4). A field whose type
changed, or a type the reader lacks, throws `SerializeException` rather than silently
producing an incoherent value.

A stream is **portable**: it names its types by their canonical names (`Item`, `int32`,
`array<int32,0>`, `tuple<int32,string>`), never by a number internal to the executable,
and is written little-endian. Another program that declares the same types — in any
order, next to any others — reads it back, on the same machine or another, whichever VM
wrote it.

A class value is written with its **dynamic** class: a `Pair` whose field holds a
`Special extends Item` comes back with a `Special` in it, and `deserialize<Item>` accepts
a stream whose root is a `Special` (the result `is Special`). Each class met that way is
listed in the stream's type table, and the reading program must have it too.

Maps are written entry by entry, in their order, each key and value with its type:

```koloq
var stock : map<string, int32> = { "apples": 4, "pears": 0 }
var copy : map<string, int32> = serialize.deserialize<map<string, int32>>(serialize.serialize<map<string, int32>>(stock))
io.println("{copy["apples"]}")   // 4
```

A function value, a pointer, a `future` and an actor cannot be serialized: they have no
meaning outside the running process. The exception names the type and the field that holds
one (`WithFunction.f: a function cannot be serialized`).

## 60.2 Cycles and Shared References

Serializing a class-instance graph preserves both **aliasing** (two fields pointing at
the same object stay pointing at the same object after a round-trip) and **cycles**
(a node whose `next` is itself survives), via an internal memo table deduplicated by identity:

```koloq
class Node {
    var name : string
    var next : Node
    fn init(n: string) {
        self.name = n
        self.next = self          // self-reference: a cycle
    }
}

var a : Node = Node("a")
var blob : array<uint8> = serialize.serialize<Node>(a)
var restored : Node = serialize.deserialize<Node>(blob)
restored.name = "b"
io.println(restored.next.name)    // b: restored.next is restored itself
```

## 60.3 Inspecting a Stream Without Decoding

```koloq no-check
peek_type_name(data: array<uint8>) -> string    // the root type's canonical name
format_version(data: array<uint8>) -> uint32    // the wire format version (see FORMAT_VERSION)
```

`serialize.FORMAT_VERSION : uint32` is the version this library writes and reads.

Useful to pick the right target type before calling `deserialize<T>`, e.g. when a buffer
might hold one of several known types:

```koloq
if serialize.peek_type_name(blob) == "Item" {
    var item : Item = serialize.deserialize<Item>(blob)
}
```

Both throw `SerializeException` if the header is absent or invalid.

## 60.4 Reading Another Version of a Type

A stream describes each type it holds by its name and the names and types of its fields.
The reader matches them with its own types **by name**, so a type may change between the
program that writes and the program that reads:

| What changed for the reader | What happens |
|---|---|
| a field the stream has is gone | it is read and dropped |
| a field the stream lacks was added | it takes the value its declaration gives it (`var visits : int32 = 1`), or zero when it has none |
| the fields are in another order | nothing: fields go by name |
| an enum's members are in another order | nothing: a member is read by its name |
| a field's type changed | refused: `Account.balance: its type is not the same here` |
| an enum member present in the stream was renamed or removed | refused: `Level.GOLD: this member is not known here` |
| a `#flags` enum is no longer `#flags` | a value of one member is read; a combination is refused: its type is not the same here |
| a class of the stream is missing | refused: `Circle: this class is not known here` |

```koloq no-check
// the program that wrote the stream
class Account {
    var owner : string
    var legacy : string
}

// the program that reads it: `legacy` is skipped, `currency` takes its value
class Account {
    var owner : string
    var currency : string = "EUR"
}
```

A value of a `#flags` enum ([16.9](16-enums.md#169-flags-flags)) is written as the names of
its members: `Access.READ | Access.EXEC` is read back as the reader's `READ | EXEC`. A value
with a bit that no member can name (such as `~Access.READ`, whose bits go past the members) is
refused by `serialize`.

A field marked `transient` is neither written nor read: after reading, it holds the value
its declaration gives it.

## 60.5 Errors

Every failure mode — `T` (or a nested field) is not serializable, an internal anti-DoS
depth/size guard was exceeded, or (for `deserialize`/`peek_type_name`/`format_version`)
the buffer is absent, truncated, corrupt, has an unknown format version, or holds a type
the reading program cannot read — raises `SerializeException` (extends `Exception`, see
[`root`](48-root.md)). Its `message` says why, and names the type and the field when
there is one:

| `message` | Meaning |
|-----------|---------|
| `not a serialize stream` | Too short for a header, or not starting with the format's magic number. |
| `format version N, not M` | Written by another version of the format. |
| `a corrupt type table` / `a truncated type table` | The type table is too large, or cut short. |
| `the stream holds 'A', not 'B'` | The root type is `A`; `deserialize<B>` was asked for (and `A` is not a class derived from `B`). |
| `A: this class is not known here` | The stream holds an instance of class `A`, which the reading program lacks. |
| `A.f: its type is not the same here` | The field `f` of `A` has another type in the reading program. |
| `E.M: this member is not known here` | The stream holds the member `M` of the enum `E`, which the reading program's `E` lacks. |
| `E: its type is not the same here: a set of members, and the enum is not #flags` | The stream holds a combination of `#flags` members, and the reading program's `E` is a plain enum. |
| `the value 9 of the enum E has bits (8) that no member can name` | (`serialize`) A `#flags` value holds a bit that no set of its members gives. |
| `A.f: a function cannot be serialized` | (`serialize`) The field `f` of `A` holds a function; the same for a pointer, a future, an actor. |
| `` `A` is an exclusive class: it is not serialized (it holds `B` in `A.f`) `` | (`serialize`) The value holds an object of an exclusive class ([31.11](31-classes.md#3111-objects-never-copied-exclusive-class)): a file, a socket, a process belongs to this process. The part in parentheses says why `A` is exclusive, when it is so by what it holds. |
| `a truncated or corrupt stream` | The values are cut short or malformed. |

```koloq
try {
    var item : Item = serialize.deserialize<Item>(blob)
} catch (e : serialize.SerializeException) {
    io.println("refused: {e.message}")    // e.g. refused: Item.v: its type is not the same here
}
```

`deserialize` raises **`UnreadableValueException`**, a `SerializeException` with the same
message, when the bytes do not give a value of `T`. Its fields say where and why, for a
program that tests them: `type_name`, `field` (empty for the value itself) and `reason`, an
`UnreadableReason` -- `TRUNCATED`, `CORRUPT`, `FORMAT_VERSION`, `OTHER_TYPE`, `UNKNOWN_TYPE`,
`FIELD_CHANGED`, `UNKNOWN_MEMBER`. A refusal for no fault of the bytes (a guard) stays a
`SerializeException`; a `catch` of `SerializeException` takes both.

```koloq
import io
import serialize

fn main() {
    try {
        var n : int32 = serialize.deserialize<int32>(serialize.serialize<string>("seven"))
        io.println("read {n}")
    } catch (e : serialize.UnreadableValueException) {
        if e.reason == serialize.UnreadableReason.OTHER_TYPE {
            io.println("not an int32: {e.message}")
        }
    }
}
```

## 60.6 Limitations

- **Types are matched by name**: two programs must declare a type under the same
  (module-qualified) name for one to read the other's stream; a renamed type or field is a
  new one (the old field is dropped, the new one takes its declared value).
- **A field's type does not change**: a field whose type changed is refused, not converted.
- **Map keys** are written as the key type is: integers, floats and strings are read back.
- **An exclusive class is refused when the program compiles**, when the type shows it:
  `serialize<T>` declares `<T is not exclusive>` (`KQC-E260`). One a subclass hides is
  refused when the program runs. A
  `transient` attribute is not written: `deserialize` gives it by its initializer, after
  the other attributes are read.

The format is described in `doc/format/serialize.md` of the Koloq repository.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/serialize/`](../demo/serialize/):
- [`main.kq`](../demo/serialize/src/main.kq)
- [`README.md`](../demo/serialize/README.md)

---

Continue to [`encoding.binary`](61-encoding.binary.md).
