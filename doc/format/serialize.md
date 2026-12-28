# The `serialize` stream

The binary format `serialize.serialize<T>` writes and `serialize.deserialize<T>` reads. The
codec is in the C VM (`vm/src/native/serialize_natives.c`); `serialize.kq` is its
wrapper. A stream is **portable**: little-endian whatever the machine, and it holds no number
of the VM's type table, so another program with the same types, on another machine, reads it
back.

A stream is **read by names**. It describes each type it holds by its name and the names and
shapes of its fields; the reader matches them with its own types by name. A field the stream
has and the reader's type has not is skipped; a field the reader's type has and the stream has
not takes the value its declaration gives it. A type may thus gain or lose fields between the
program that writes and the program that reads, and a stream written before such a change is
still read.

All integers are little-endian. `u8`, `u32`, `u64` are unsigned; `str` is a `u32` byte length
followed by the UTF-8 bytes.

## 1. The stream

```text
magic        u32     0x4B515A31 ("1ZQK" in memory)
version      u32     1
root name    str     the canonical name of the root's type (section 5), for peek_type_name
type table           section 2
root shape           section 3
root value           section 4, read with the root shape
```

`magic` and `version` keep their offsets (0 and 4) in every version: `format_version` reads
them without decoding the rest. A reader refuses a version it does not know.

## 2. The type table

```text
count        u32
for each type:
    kind     u8      1 class, 2 struct, 3 tuple, 4 enum, 5 variant
    name     str     its canonical name (section 5); empty for a tuple
    then, by kind:
      class, struct:  field count u32, then per field: name str, shape
      tuple:          element count u32, then per element: shape
      enum:           member count u32, then per member: name str
      variant:        arm count u32, then per arm: shape
```

A class lists **every** field of an object of that class, its parents' included, in the order
of its layout; a field marked `transient` is not listed (it is neither written nor read), nor are
an exception's `cause` (`Exception.cause`, an address in its process) and its `stack_trace` (the
frames of its process's code), both read back as none. A
shape that names another type of the table (section 3) gives its index; the table holds every
type the value reaches: each class an object of the graph has as its dynamic class, each
struct, tuple, enum and variant a field or an element is of.

## 3. Shapes

A shape is the type of a field, an element, an arm or the root, as the stream writes it:

```text
code u8, then:
   1  bool        2  int8       3  int16      4  int32      5  int64
   6  uint8       7  uint16     8  uint32     9  uint64
  10  float32    11  float64    12  char      13  wchar
  20  string
  21  array      element shape, fixed size u32 (0 for a dynamic array)
  22  map        (nothing more: a map's entries carry their own shapes, section 4)
  23  type       index u32 in the type table
```

A function, a pointer, a `future` or an actor reference has no shape: the writer refuses a
value that holds one, naming the type and the field.

## 4. Values

| shape | value |
|---|---|
| a primitive | its bytes, at its width (`bool`, `int8`, `uint8`, `char`: 1; `int16`, `uint16`: 2; `int32`, `uint32`, `float32`, `wchar`: 4; `int64`, `uint64`, `float64`: 8) |
| `string` | `u8` 0 (null) or 1, then a `str` when 1 |
| `array` | `u8` 0 (null) or 1, then when 1 the element count `u32` and each element |
| `map` | `u8` 0 (null) or 1, then when 1 the entry count `u32` and for each entry, in the map's order: the key's shape and the key, the value's shape and the value. A map keeps the type of each key and each value, entry by entry; a key is an integer or a string |
| a class | `u8` 0 null, 1 a new object, 2 an object written before. A new object: the index `u32` of its dynamic class in the table, then its fields, in the table's order. An object written before: its number `u32` -- the objects are numbered 0, 1, 2... in the order they are first written |
| a struct | its fields, in the table's order |
| a tuple | its elements |
| an enum | the index `u32` of its member in the table's list. A `#flags` value that is no member: `u32` `0xFFFFFFFF`, a count `u32`, then that many member indices `u32` (below) |
| a variant | the index `u32` of its arm in the table's list, then the arm's value |

**A `#flags` value** that a member has -- one bit, a member that names several (`ALL = 7`), a
member of value 0 -- is written as that member's index, the first such member's. Any other value
is written as the set of the members that name it: in the table's order, each member whose bits
are all in the value and that adds a bit to those of the members already listed. No bit set and no
member 0 gives a count of 0. A value with a bit that no member so listed holds is refused when it
is written: a bit of no member, or one only a member with other bits has (`ALL = 15` alone for bit
8, in `9`). The type table says nothing of `#flags`: it lists an enum's members, as for any enum.

With `#flags enum Access { READ, WRITE, EXEC, ALL = 7 }`, whose table lists them in that order:

| value | bytes, as `u32` |
|---|---|
| `READ` | `0` |
| `ALL`, or `READ \| WRITE \| EXEC` | `3` |
| `READ \| EXEC` | `0xFFFFFFFF` `2` `0` `2` |
| no bit | `0xFFFFFFFF` `0` |

Shared objects and cycles are written once and referred to after: the graph is rebuilt as it
was.

## 5. Canonical names

A type is named as its declaration names it in the program, its module first
(`shapes_Square`, `Point` in a program); a generic instance with its arguments
(`Box<int32>`); a primitive by its keyword; `string`; an array `array<T,N>`; a map
`map`; an anonymous tuple `tuple<T1,T2>` and an anonymous variant `variant<T1,T2>`. Two programs that declare the same type in the same module give
it the same name.

## 6. Reading

The reader matches the stream's types with its own:

- **the root** must be the type `deserialize<T>` asks for: its shape and `T` agree (a class
  root may be any class that is `T` or derives from it);
- **a class or a struct** by its name; a class read where a field is of class `B` must be `B`
  or a class derived from it. Its fields by name: a field the stream lists and the reader's type
  has not is read and dropped; a field the reader's type has and the stream does not list keeps
  the value its declaration gives it -- for a class, the reader runs the class's field
  initialisers (`Class@__init_fields__`, parents first) before it writes the fields it read;
  for a struct, zero;
- **a field of both** must have the same shape on both sides (a primitive the same primitive, a
  type the same type by name...), else the stream is refused, naming the type and the field;
- **an enum** by its name, a member **by its name**: its value is the reader's; a member the
  reader does not have refuses the stream. A set of members (section 4) reads as the OR of the
  reader's values of them, and only into an enum that is `#flags` for the reader;
- **a variant** by its kind, an arm by its shape: a field, an element or a map's value of variant type is read into the reader's variant there (a map's declared value type is its companion tuple `map#N_map_def`), whatever the variant's canonical name; the arm the value uses is the reader's arm of the same shape, whatever its rank, and an arm the reader lacks refuses the stream, naming the field, the arm and the variant (`` Msg.p: the arm `bool` of `variant<int32,string,bool>` is not known here ``);
- **a tuple** by its shape.

An object only a dropped field held is still numbered (section 4): a later reference to it,
from a field the reader keeps, refuses the stream.

## 7. Refusals

Every refusal throws a `serialize.SerializeException` whose message says what and where: the
type and the field that cannot be written (a function, a pointer, an actor), a stream that is
truncated or malformed, a type the reader does not have, a field whose shape changed, a member
the reader's enum does not have, a set of members read into an enum that is not `#flags`
(`FIELD_CHANGED`), a `#flags` value no member can name, the depth limit.

A refusal to read also leaves, on the actor that read, **why** -- for `serialize.kq`, which
reads it with `__serialize_last_refusal()` in its handler of the refusal, before anything else:
a line `<reason>\t<type>\t<field>`. The reason is a number of `serialize.UnreadableReason`:

| reason | the bytes |
|---|---|
| 1 `TRUNCATED` | end before the value does |
| 2 `CORRUPT` | are no value of this format |
| 3 `FORMAT_VERSION` | are of another version of the format |
| 4 `OTHER_TYPE` | hold a value of another type than the one asked |
| 5 `UNKNOWN_TYPE` | name a type this program does not have |
| 6 `FIELD_CHANGED` | give a field a type it does not have here |
| 7 `UNKNOWN_MEMBER` | name a member this program's enum does not have |

0 is a refusal for none of these (out of memory, a field initializer that failed, the depth
limit), or no refusal. `<type>` is the type where reading stopped and `<field>` its field, each
empty when none. An image's restore (`image.md`) leaves its refusals the same way.

Limits, against a malicious stream: 64 levels of nested values, 1,048,576 objects, 65,536
types.
