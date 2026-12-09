# 3. Types and RTTI

> **In short.** Every value of the VM carries a **type identifier**: 0 to 20 for the
> primitives, 0x100 and above for the program's types. These user types are described
> by the **RTTI table**, loaded from the `.kqx`: kind (class, struct, enum…), fields,
> methods, parents. The same section describes the globals; functions and their locals
> go into the module's function table ([04](04-loading.md)). Everything that must know
> the size or the layout of a value consults the RTTI: frame slots, fields, elements,
> the garbage collector, `serialize`, `lang.rtti`. Two rules shape the chapter: **a
> by-value composite occupies its own slots** (3.6), and **every memory read or write
> takes its type from a table, never from the instruction** (3.7 bis).

| | |
|---|---|
| **Code** | `include/kqvm/types.h` (identifiers, value codec), `include/kqvm/rtti.h`, `src/core/rtti.c`; loading in `src/core/loader.c` (`kqvm_parse_one_type`, `kqvm_parse_type_registry`, `kqvm_parse_globals_table`) and `src/core/program.c` (`kqvm_parse_rtti`, `kqvm_program_slot_counts`); uses in `src/core/cpu.c` (`kqvm_vm_load_typed`, `kqvm_vm_store_typed`, `kqvm_vm_is_composite_tag`, `kqvm_vm_composite_to_slots`, `L_CAST`) and `src/core/runtime.c` (`kqvm_cast_value`) |
| **Prerequisites** | [02 Memory](02-memory.md) (frame slots, object header), [04 Loading](04-loading.md) |

---

## 3.1 The type identifier space

An identifier is an `kqvm_type_id_t` (`uint32_t`). The same number is used everywhere:
tag of a frame slot (`kqvm_slot_t.tag`, a `uint32_t`), tag of an `kqvm_val_t`, header of
a heap object, `K[]` entry that names a type (`newobj`, `newarr`, `cast`…), operand `C`
of `narrow`, tables of locals, fields and globals. Hence a fixed numbering:

| Range | Content |
|---|---|
| 0–11 | signed integers (0–3), unsigned integers (4–7), `FLOAT32`/`FLOAT64` (8–9), `BOOL`, `CHAR` |
| 12, 13 | `STRING` (8-byte reference); `STR_VALUE`, kind of the text block, never the tag of a slot |
| 14–18 | `POOL`, `ADDRESS`, `WCHAR`, `ACTOR_REF`, `FUTURE` |
| 19 | `INTERIOR`: an address **inside** an object, produced by `itemaddr` (the address of an element). Never followed as a root, never read as an object; compaction moves it with its block |
| 20 | `OBJREF`: a reference to the **start** of a heap object, held by VM code (temporary root of a native in its reply slot). Traced through the object's header |
| 255 | `KQVM_TYPE_NONE`: absent value, function without a return value |
| ≥ 0x100 | `KQVM_USER_TYPE_ID_START`: the program's types, described by the RTTI |

Two slot tags are not types: `KQVM_SLOT_EMPTY` (0, the value of `INT8`) for a slot never
written, and `KQVM_SLOT_CONTINUED` (`0xFF`), reserved for a debugger's display and never
stored ([2.3](02-memory.md#23-the-frame-slot-kqvm_slot_t)).

`INTERIOR` and `OBJREF` exist only at run time: they appear in no file and no compiler
emits them.

The family tests (`kqvm_type_is_signed_int`, `_unsigned_int`, `_float`) rely on the
ranges being contiguous: never insert a primitive in the middle. The inline integer
widening of `cast` also relies on this order (`(t & 3) > (from & 3)`: the width is in
the two low-order bits).

The functions of `types.h` (`kqvm_primitive_size`, `kqvm_primitive_slot_size`,
`kqvm_val_decode`, `kqvm_val_encode`) **have no access to the RTTI**. For any identifier
≥ 0x100, they assume an 8-byte reference. This is right for a class or an array, wrong
for a struct (wider) and for an enum (4 bytes): any code that can meet these types goes
through the functions of `rtti.h` (3.7, 3.10).

## 3.2 The RTTI table

`kqvm_rtti_table_t` is filled by the loader:

| Field | Content |
|---|---|
| `entries[capacity]` | one `kqvm_type_desc_t` per user type, indexed by `type_id - 0x100` |
| `facts[capacity]`, `facts_valid`, `facts_count` | the precomputed answers per type (below) |
| `trace_slots`, `trace_ranges` | per type, the list of offsets the collector follows (reference to read, or composite stored in place), computed when the table is frozen ([11](11-garbage-collector.md)) |
| `hidden_words`, `hidden_ranges` | per class, the offsets of its hidden words (3.9), computed with the tracing lists |
| `prim_pointer_to[0x100]` | for each primitive `T`, the identifier of the registered `pointer<T>`, or 0 |
| `globals[global_count]` | one `kqvm_global_desc_t` per global: absolute address, type, size, name |
| `strings[string_count]` | the string pool of the RTTI section; every `name_idx` refers to it |
| `string_ext`, `string_ext_ctx` | strings of a loaded `.kqd`, beyond `string_count` (see [17](17-libraries.md)) |
| `reflect_any_class`, `reflect_any_addr_offset` | the class `lang_reflect_Any` and the offset of its `_addr` field, which the GC traces as a reference ([11](11-garbage-collector.md)) |
| `map_entry_type_id` | the type `__koloq_map_entry` of the base library (0 without `map`): the GC reads its `value` word according to the neighbouring `val_kind`, never as a raw address |
| `functions`, `function_count` | `kqvm_function_desc_t` descriptors with byte ranges; the loader leaves them empty: a module's functions are its `kqvm_fn_t` (3.5) |

The program's table is created at its final capacity, `kqvm_dynlib_type_table()`:
`KQVM_TYPE_TABLE_MAX` (2^20) entries by default, `kqvm --type-table N` for fewer
([3.14](#314-fixed-limits)); reserved and not committed, it costs only the pages of the
entries written, and it does not move once the program runs. The own table of a `.kqd`
starts at `KQVM_DYNLIB_DEFAULT_TYPE_TABLE` (4096); a setter that receives an identifier
beyond it **grows** it (capacity doubled, entries copied, facts to recompute), up to
`KQVM_TYPE_TABLE_MAX`: identifiers are not dense.
`kqvm_rtti_get(table, id)` is a plain indexed access; it returns `NULL` for a primitive
or an identifier beyond the capacity, and an entry of kind `KQVM_TDK_NONE` for an
identifier never registered.

The reading order of the RTTI section (`kqvm_parse_rtti`, `program.c`):

```mermaid
flowchart LR
    S["string pool"] --> T["types<br/>kqvm_parse_one_type"]
    T --> G["globals<br/>POOL retyped STRING"]
    G --> P["pool constants table<br/>(skipped: K[] carries the addresses)"]
    P --> F["functions<br/>kqvm_fn_t"]
    F --> C["fields<br/>kqvm_field_t"]
    C --> K["class parents checked"]
    K --> I["tagged blocks<br/>IMPT, RCVR, XCLS, OWNT, fsig, tnam"]
    I --> Z["kqvm_rtti_freeze"]
    Z --> N["kqvm_program_slot_counts<br/>parameter and result slots"]
```

Freezing comes before computing the slots of each function, which needs the size of
the parameter and result types (3.5).

**The precomputed facts.** Frame slots, fields and the GC ask the same questions of
every value. `kqvm_rtti_freeze` computes the answers of `kqvm_type_facts_t` once per
type:

| Fact | Getter | Question |
|---|---|---|
| `value_composite` | `kqvm_rtti_is_value_composite` | by-value composite? (3.6) |
| `is_enum` | `kqvm_rtti_is_enum` | enum, typedef included? (3.10) |
| `reference_field` | `kqvm_rtti_is_reference_field` | is a field of this type an address to follow? |
| `holds_id` | `kqvm_rtti_holds_id` | 8 bytes that are an identifier and not an address (`future<T>`, value of an actor class)? |
| `holds_arrays` | `kqvm_rtti_holds_arrays` | by-value composite that contains an array, at any depth (copied with it by `aown`)? |
| `storage_size` | `kqvm_rtti_field_storage_size` | room of a field (3.7) |
| `type_size` | `kqvm_rtti_type_size` | size of a value (3.7) |
| `pointer_to` | `kqvm_rtti_pointer_to` | identifier of the registered `pointer<T>`, or 0 (3.6) |

A getter reads the fact when `facts_valid` is set and the index is below
`facts_count`; otherwise it computes it from the descriptor. Every `kqvm_rtti_set_*`
resets `facts_valid` to 0: a table never frozen (tests) gives the same answers, more
slowly. `kqvm_rtti_freeze` also locates `lang_reflect_Any` and `__koloq_map_entry`. A
`.kqd` that adds types above those of the program calls
`kqvm_rtti_compute_facts_range`, which computes their facts and then raises
`facts_count`; these types have no tracing list, the collector walks their fields.

**`exclusive` classes (`XCLS` block).** The loader reads the block
(`kqvm_parse_exclusives`, `program.c`): a `u32` count, then per class its `u32`
identifier and its `u8` kind, which is 1; any other kind refuses the section. The
identifiers are relocated when a `.kqd` is imported. `kqvm_rtti_mark_exclusive` sets the
descriptor's `exclusive` mark on the listed classes, then recomputes rule 4 up to a
fixed point over the range of new types: the whole program at load time, the range of a
`.kqd` when it is imported. A class becomes `exclusive` if it extends one, or if one of
its non-`transient` fields holds one (directly, as an array element, in a struct, a
tuple, a variant). The keys and values of a `map` are not described: the linker's list
covers them. An actor class never is. A file without the block has no `exclusive`
class. C tests: `test_rtti_facts`, `test_exclusive_classes_follow_rule_4`. What the mark
changes: [15](15-actors.md) (copying).

## 3.3 Type descriptors

`kqvm_type_desc_t` is a single structure for every kind; `kind` says which fields are
meaningful. The loader maps each kind of the file to a setter:

| Kind on the wire | `kind` | Setter | Fields filled |
|---|---|---|---|
| `ARRAY` | `KQVM_TDK_ARRAY` | `kqvm_rtti_set_array` | `element_type_id`, `fixed_size` (0 = dynamic) |
| `FUTURE` | `KQVM_TDK_FUTURE` | `kqvm_rtti_set_future` | `element_type_id` (the `T` of `future<T>`) |
| `POINTER` | `KQVM_TDK_POINTER` | `kqvm_rtti_set_pointer` | `element_type_id` (the pointed-to type) |
| `CLASS`, `ACTOR` | `KQVM_TDK_CLASS` | `kqvm_rtti_set_class` + `kqvm_rtti_set_actor_class` | `parent_type_ids`, `fields`, `methods`, `is_actor` |
| `STRUCT` | `KQVM_TDK_STRUCT` | `kqvm_rtti_set_struct` | `fields` |
| `TUPLE` | `KQVM_TDK_TUPLE` | `kqvm_rtti_set_tuple` | `fields` |
| `VARIANT` | `KQVM_TDK_VARIANT` | `kqvm_rtti_set_variant` | `variant_arms` (`tag_value`, `type_id`) |
| `ENUM` | `KQVM_TDK_ENUM` | `kqvm_rtti_set_enum` + `kqvm_rtti_set_enum_members` | `enum_members` (`name_idx`, `value`): the schema hash of `serialize` folds them in |
| `TYPEDEF` | `KQVM_TDK_TYPEDEF` | `kqvm_rtti_set_typedef` | `parent_type_ids[0]` = the designated type |
| `FUNCTION` | `KQVM_TDK_FUNCTION` | `kqvm_rtti_set_function` | nothing (parameters and return type read and discarded) |
| `EXTERNAL` | stays `NONE` | `kqvm_rtti_set_type_name` | the name only, for the import of a `.kqd` |

All keep their name (`name_idx`); for `ARRAY`, `FUTURE` and `POINTER`, whose setter
takes no name, the loader also calls `kqvm_rtti_set_type_name`. `STRING` is read and
ignored; `PRIMITIVE` or an unknown kind **fails the loading**, rather than misalign the
reading of the following entries. Once the functions and fields are read,
`kqvm_rtti_class_parents_ok` refuses a file in which a class has as parent anything
other than a class or an external type, naming the class.

- **An actor class is a class** (same layout, vtables, GC walk); only `is_actor`
  distinguishes it: a deep copy (`clone`) keeps the same address for an actor instance
  instead of duplicating it, and a value of an actor class is an actor identifier
  (`holds_id`), never an address.
- **`parent_type_ids`** is the `extends` list of a class, or the single type designated
  by a typedef. **`element_type_id`** serves the array, the future and the pointer.
  Never read either without having checked `kind`.
- **A tuple is a tuple.** No type is treated specially because of its name: the
  compiler's internal records (function value, closure environment, iterator state,
  key-value pair of a `map`) are ordinary tuples.

For each class method, the loader also registers its signature type
(`signature_type_id`) as a `FUNCTION` type named after the method: the file does not
emit it elsewhere, and `lang.rtti.signature()` must be able to resolve it.

`retired` marks a type imported from an unloaded `.kqd`: it stays described (objects
may outlive it and the GC must trace them), but `kqvm_rtti_find_type_by_name` does not
find it.

## 3.4 Fields and methods: name and visibility

```
kqvm_field_desc_t   { type_id; name_idx; modifiers }
kqvm_method_desc_t  { name_idx; modifiers; signature_type_id }
```

`modifiers` is an `KQVM_MODIFIER_*` mask: `VIRTUAL` 1, `STATIC` 2, `PRIVATE` 4,
`PUBLIC` 8, `PROTECTED` 16.

`kqvm_rtti_set_class` and `kqvm_rtti_set_struct` receive only the field types and set
`name_idx` and `modifiers` to 0. The loader then sets the real values with
`kqvm_rtti_set_field_meta`; a struct field has no modifiers on the wire, a tuple element
has neither name nor modifiers.

These descriptors describe a **type**; instructions do not read their fields there:
`getf`/`setf` go through the module's field table (3.7 bis), which gives offset and
type directly.

Consumers: `lang.rtti` (name, visibility and offset of a field), and
`kqvm_rtti_field_offset_by_name`, which locates a field by its name, parents first, when
the VM must itself touch a field declared by the standard library (`cause` and
`stack_trace` of a raised exception, `message` of a standard exception, `_addr` of
`reflect.Any`); `lang.reflect` and the debugger use it too. A field found in a parent is
at its offset in that parent, plus the room of the parents that precede it (3.9).

A method's name is the compiler's **mangled** name, to be treated as an opaque string.
The vtable of a class is built by the VM from these names: for each virtual slot
(`kqvm_rtti_virtual_method_slots`), the class that implements it
(`kqvm_rtti_resolve_virtual_impl`), then the function named `Class@method` in the
function table of the program or of a loaded module (`kqvm_vm_vtable_index`,
[08](08-classes.md)).

## 3.5 Functions and their locals

A function runs in a **slot window** ([06](06-calls.md)); each slot carries its tag.
What the tag does not say (the extent of a by-value composite, the name of a variable),
the module's **function table** says. The loader reads it from the RTTI section
(`kqvm_parse_functions`, [04](04-loading.md)):

```
kqvm_fn_t
  code, start, count       its words: code[0] is word `start` of TEXT, `count` words
  name_idx                 "Class@method" for a method, mangled name otherwise
  return_type              KQVM_TYPE_NONE (255) for a function without a return value
  params                   number of parameter records (the first ones of `locals`)
  param_count              number of SLOTS of the parameters, computed after freezing
  frame_size               slots the function touches, callee windows excluded
  ret_slots                payload slots of a composite result (0 otherwise)
  k, k_count               K[]: the typed constants
  tries, try_count         the static try table (09)
  locals, local_count      parameters, then locals, flattened
  module, field_base       its module; the start of its block in the field table

kqvm_local_t
  name_idx, type_id
  slot                     its first slot
  start, end               word range [start, end) where the local is live;
                           {0, UINT32_MAX} for a parameter
```

For an instance method, `locals[0]` is the implicit `self`, in slot 0: a nested call
from a native (`kqvm_vm_nested_find`) and an actor message
(`kqvm_vm_actor_setup_message`) read its type there.

**Parameter slots.** The file gives each parameter's first slot; a by-value struct or
tuple takes its tag slot and `⌈width / 16⌉` payload slots there, a variant a single
one. Once the types are frozen, `kqvm_program_slot_counts` derives `param_count` (the
slot after the last parameter: a call zeroes the callee's window from there) and
`ret_slots` (the file's flag says "composite result", the width comes from the type
registry). An unknown width or parameters beyond `frame_size` get the file refused.

**Why live ranges.** The compiler reuses the same slot for locals of sibling blocks,
which are never live at the same time, with different types. The slot number alone is
therefore not enough: the `pc` is needed too.

```
fn f() {                      slot   word range      type
    { var a : int32  ... }    3      [10, 24)        int32
    { var p : Point  ... }    3      [24, 40)        Point: slots 3 (tag) and 4 (payload)
}
at word 30, slot 4 is part of p; at word 12, it is free
```

A scalar or reference slot describes itself by its tag; it is the **payload slots** of
a composite, without a tag of their own, that only the table can recognise. The
collector (`kqvm_vm_walk_frame`, [11](11-garbage-collector.md)) therefore reads, for
each frame, the composite locals live at the frame's `pc` and traces their bytes as a
value of their type; the other slots are traced by their tag. The debugger uses the
table to name variables, stack traces to name functions.

**Globals** are described by their absolute address: base of the segment (0 for DATA,
`data_size + pool_size` for BSS, the address the registry gave a `.kqd`) plus the
offset read from the file. An instruction names them by their **index** in the module's
table (`loadg`, `storeg`, `leag`); the collector and `kqvm_actor_import_global` start
from the address. A global that the linker typed `POOL` (a string initialised by a
constant) is retyped `STRING` at load time (`kqvm_retype_pool_globals`): the program may
store a heap string in it, which the collector must then follow.

## 3.6 By-value composite, by-reference composite

This is the central distinction of the RTTI.

| | By reference | By value |
|---|---|---|
| Kinds | class (actor included), array, future, pointer, function, typedef to a reference | struct, tuple, variant, typedef to one of them |
| What a field, an element holds | an 8-byte address | the composite's bytes, in place |
| In the slots of a frame | one slot: the tag and the address | struct, tuple: a tag slot then `⌈width / 16⌉` payload slots; variant: one slot, the value of its arm |

`kqvm_rtti_is_value_composite(table, id)` says whether a type is by value: true for
`STRUCT`, `TUPLE` and `VARIANT`, without exception, and for a typedef to one of them
(3.11). Code that needs the structural kind goes through `kqvm_rtti_get_true` or
`kqvm_rtti_true_type_id`.

### A struct or a tuple in the slots

The tag slot carries the composite's type; the following slots hold its bytes laid out
as in the heap (3.8), without a tag (`kqvm_vm_composite_to_slots`).
`kqvm_vm_is_composite_tag` (`cpu.c`) says whether a tag designates such a composite: a
user identifier, by value, and not a variant.

```
struct Point { x: int32; y: float64 }        kqvm_rtti_type_size = 12: 1 payload slot

 slot k   ┌──────────────┬──────┬───────────────────────────┐
          │ tag = Point  │ aux  │ (unused)                  │
          └──────────────┴──────┴───────────────────────────┘
 slot k+1 ┌──────────────┬──────────────────────┬───────────┐
          │ x  (4)       │ y  (8)               │ 0 (4)     │   bytes 0..11 of the Point
          └──────────────┴──────────────────────┴───────────┘
```

What each instruction does with a composite `T` in the slots:

| Instruction | Effect |
|---|---|
| `move d, s` | copies `1 + ⌈size(T) / 16⌉` slots (`memmove`) |
| `ret s` | returns the tag slot and the `ret_slots` payload slots into the caller's result slot, which has reserved them ([06](06-calls.md)) |
| `sgetf d, s, F` / `ssetf d, F, s` | reads or writes field `F` in the slot's payload; `ssetf` also sets the tag of the destination slot (the field's owner type), so that a local written field by field is a complete composite |
| `getf` / `setf`, field of type `T` | copies the bytes between the object and the slot's payload |
| `geti`, `pop`, element `T` | copies the element into the tag slot and the payload slots |
| `seti`, `push`, `insert`, element `T` | copies the payload into the element |
| `lea d, s` | returns the address of the first payload slot, tag `ADDRESS` |
| `clone d, s` | copies the bytes into a heap block, deep copy (`deepcopy.c`), then copies the result back into the slots |
| `aown d` | copies the arrays the composite contains (`kqvm_copy_arrays_in_value`) |
| `newobj d, T` | allocates a block of `size(T)` bytes; `d` receives its **address**, tagged (`kqvm_cpu_alloc_tag`) `T` itself for a reference type (class, array, `string`…), `pointer<T>` for a type held by value (struct, tuple, variant, enum) or a scalar, or `T` if the program registers no `pointer<T>` (hand-written KQA) |
| `cast d, pointer<T>` to `T` | reads the pointed-to `T` into the slots (`kqvm_vm_composite_to_slots`) |
| native: argument | the adapter puts the tag and the bytes into a slot of the natives' convention, at their width ([6.6](06-calls.md#66-natives-the-adapter)) |
| native: result | the bytes of the reply slot come back into the payload of the result slot |
| actor message | the argument travels by the address of its bytes, the transfer copies them onto the receiver's heap, the message frame receives them in its slots |
| return of a nested call (`reflect.invoke`, FFI callback) | the value is copied into a heap block and returned to the native by its address (`kqvm_vm_nested_call`): a C value internal to the native |

The VM never invents a pointer identifier: it tags with a `pointer<T>` that the program
**registers**, read from the `pointer_to` fact of `T` (`kqvm_rtti_pointer_to`;
`prim_pointer_to` for a primitive `T`). The first registered pointer to `T` wins. A
`newobj` whose `kqvm_rtti_type_size(T)` is 0 (future, function, unregistered type)
raises a fault.

### A variant in a slot

In memory (field, element, global), a variant is `[arm tag u32][value]` (3.8). In a
slot, it **is** the value of its arm, tagged with the arm's type; nil is an `ADDRESS`
slot holding 0. `kqvm_vm_load_typed` reads the arm tag, then the value at its width;
`kqvm_vm_store_typed` finds the arm from the slot's tag (`kqvm_vm_variant_arm_of`, a
`POOL` string constant counting as `STRING`) and writes both. A struct or tuple arm is
not copied on reading: the slot receives the address of its bytes in the variant,
tagged `pointer<arm>`, and writing copies those bytes back. So no type is guessed: the
slot's tag says the arm.

## 3.7 Three different sizes

Three functions answer three distinct questions; confusing them shifts fields or
overflows slots. `kqvm_rtti_type_size`: the size of **a value** (`newobj`, copy of a
composite, payload slots). `kqvm_rtti_field_storage_size`: the room of **a field** in a
class, a struct or a tuple. `kqvm_rtti_array_element_size`: the room of **an element**
of an array.

| Type | `type_size` | `field_storage_size` | `array_element_size` |
|---|---|---|---|
| primitive | its size | its size | its size |
| class | the whole object (vtable + fields) | 8 | 8 |
| array | 8 | 8 | 8 |
| pointer | 8 | 8 | 8 |
| future, function, typedef to a reference | 0 | 8 | 8 |
| typedef to a primitive, an enum, a struct, a tuple or a variant | as its target | as its target | as its target |
| enum | 4 | 4 | 8 (`kqvm_primitive_size`) |
| struct, tuple | sum of the aligned fields | = `type_size`, in place | = `type_size`, in place |
| variant | 4 + largest arm, rounded up to 4 | = `type_size`, in place | = `type_size`, in place |
| unregistered | 0 | 8 | 8 |

A pointer is the address it holds: `kqvm_rtti_type_size` is 8, which makes it possible
to allocate a heap cell that holds a pointer (`new pointer<T>(a)`).

The rule of `kqvm_rtti_field_storage_size`: **enum 4 bytes, struct, tuple and variant in
place, a typedef as its target when the target is stored by value, everything else 8
bytes.** "Everything else" includes every kind without a case of its own (pointer,
function, typedef to a reference, unregistered type): `map<K,V>` is a typedef to a
reference record, and a `map` field would drop to 0 bytes if the function delegated to
`type_size`.

`kqvm_rtti_is_reference_field` is derived from it: for a primitive, true only for
`STRING` and `ADDRESS`; for a user type, true except for enum, struct, tuple and
variant. It is the predicate "must the GC follow this field?", corrected by
`kqvm_rtti_holds_id` for identifiers ([11](11-garbage-collector.md)).

## 3.7 bis The type of a memory access comes from a table

**The rule.**

> An instruction never carries the type of what it reads or writes in memory. It names
> a table entry, and the entry gives the **storage type**: the one of the
> `field_storage_size` (or `array_element_size`) column of §3.7, not the type the
> program declares.

| Access | What the instruction names | Where the type comes from |
|---|---|---|
| field of an object, of a struct in slots | `getf`/`setf`/`sgetf`/`ssetf`: an index `F` in the function's block | entry `field_base + F` of the module's field table: `{owner_type, name_idx, offset, type_id}` (`kqvm_field_t`); beyond 255, the `…fx` forms carry the index in an extension word |
| array element | `geti`/`seti`…: the array and the index | the array's header (`kqvm_array_load`), its element type |
| global | `loadg`/`storeg`: an index | the module's globals table (`rtti->globals[g]`) |
| pointed-to value | `cast` of a `pointer<T>` | the pointer's pointed-to type |

The field table describes **accesses**, not types: the assembler stores an entry in it
for every `[p.x]` and every `(T) [p + d]` it meets, even if no declared field matches
`(T, d)`. Its offset counts from the first byte of the object (a class: after the
vtable word); for `sgetf`/`ssetf`, from the first payload slot.

**What the VM does with it.** `LOAD_FIELD_OR_FAULT` and `STORE_FIELD_OR_FAULT`
(`cpu.c`) copy the bytes of a composite field between the object and the slots; for any
other type, `kqvm_vm_load_typed` and `kqvm_vm_store_typed` read and write the value at its
width:

- a typedef takes the width of its target (`kqvm_rtti_true_type_id`);
- an enum is written and read on 4 bytes (`kqvm_vm_width_type`), and the slot keeps the
  enum's tag (3.10);
- a variant goes through its arm tag (3.6);
- a float of the other width is converted (the slot always holds a `double`);
- a write is done at the field's width, whatever the exact tag of the slot.

**Three consequences.**

1. **Storage, not declaration.** An `enum` takes 4 bytes as a field and 8 as an array
   element (only the first 4 are read); a class is stored as an 8-byte address; a
   by-value struct, tuple or variant is stored in place, at its `type_size`.
2. **The type does not depend on the object.** The type of a field is the entry's,
   read once in the table, never in the object's header nor from its subclass. The
   *dynamic* type of an object (for the virtual call, `istype`, `isfrom`, class `cast`,
   reflection, the GC) comes from its header, through the instructions whose role it
   is.
3. **What depends on data goes through an explicit read.** The payload of a variant is
   read according to its tag; an `fn` member is resolved through the vtable; a
   pointed-to value is read by `cast`. No slot is left to be guessed at run time.

**A pointer designates a value of its type.** A `pointer<T>` read as a value (`cast` to
something other than a pointer) gives the `T` it designates: the VM reads it at the
address (`kqvm_vm_load_typed`, or the slots of a composite), then converts it if `T` is
not the requested type. A null pointer read this way raises `NullPointerException`.

## 3.8 Layout of a struct, a tuple, a variant

A struct and a tuple have the same layout: no vtable, no inheritance, each field
**aligned on 4 before being added**. The total size is not rounded: `struct { int32;
int8 }` measures 5 bytes.

Example: `enum Color`, `struct Point { x: int32; y: float64 }` (12 bytes), and

```
struct S { a: int8; c: enum Color; p: Point; s: string }

 byte  0    1        4          8                               20               28
       ┌────┬────────┬──────────┬───────────────────────────────┬────────────────┐
       │ a  │ pad    │ c (enum) │ p : Point, in place           │ s : string     │
       │ 1  │   3    │ 4 bytes  │ ┌──────────┬────────────────┐ │ address        │
       │    │        │          │ │ x int32  │ y float64      │ │ 8 bytes        │
       │    │        │          │ │ 8..12    │ 12..20         │ │                │
       │    │        │          │ └──────────┴────────────────┘ │                │
       └────┴────────┴──────────┴───────────────────────────────┴────────────────┘
                                                            kqvm_rtti_type_size(S) = 28
```

In a frame, `S` occupies a tag slot and `⌈28 / 16⌉` = 2 payload slots.

A **variant** stored in memory is a `uint32` discriminant followed by the payload of
the active arm:

```
 byte  0          4
       ┌──────────┬──────────────────────────────────────┐
       │ tag u32  │ payload: arm type, chosen by the tag │   size = 4 + round4(max of the arms)
       └──────────┴──────────────────────────────────────┘
```

The type of the payload is not fixed by the definition: `kqvm_rtti_variant_type_by_tag`
chooses it from the value of the tag **read in memory** at each access. Tag 0 is nil.

## 3.9 Layout of a class and walking the parents

A class instance starts with a **vtable word** (8 bytes), then the fields of each class
parent in the order of the `extends` list, then its own fields. Each own field starts
at an offset that is a multiple of 4, and the size of the own fields is rounded up to
4. The vtable word of an object the VM creates holds the index of its class's vtable in
the VM, plus one, shifted one bit to the left (`KQVM_VTABLE_WORD`): an even, non-zero
number that designates nothing in the heap ([08](08-classes.md)).

```
class Base    { id: int32; name: string }                  size = 8 + 12 = 20
class Derived extends Base { flag: bool; c: enum Color; pos: Point }

 byte  0          8         12            20     21     24         28                 40
       ┌──────────┬─────────┬─────────────┬──────┬──────┬──────────┬──────────────────┐
       │ vtable   │ id      │ name        │ flag │ pad  │ c (enum) │ pos : Point      │
       │ 8        │ int32   │ address 8   │ bool │  3   │ 4        │ 12, in place     │
       └──────────┴─────────┴─────────────┴──────┴──────┴──────────┴──────────────────┘
                  └─ Base sub-object ─────┘└─ own fields of Derived ──────────────────┘
                                                         kqvm_rtti_class_size = 40
```

**Multiple inheritance: views.** `kqvm_rtti_place_parent` is the only placement rule for
parents. The **first** class parent starts at 8 and shares the vtable word. Each
**following** parent is aligned on 8 and preceded by a **hidden word** that holds its
own offset from the start of the object, shifted one bit, bit 0 set
(`KQVM_HIDDEN_WORD`); `kqvm_cpu_write_hidden_words` writes them at instantiation. A
reference to this word is the object **viewed as** that parent: a virtual call through
it starts from the real class with `self` shifted, and the collector, the compactor and
the copy between actors read the word to get back to the start of the object. Bit 0
distinguishes a hidden word (odd) from a vtable word (even).

```
class A { a: int64 }   class B { b: int64 }   class C extends A, B { c: int64 }

 byte  0        8        16             24        32        40
       ┌────────┬────────┬──────────────┬─────────┬─────────┐
       │ vtable │ a      │ hidden word B│ b       │ c       │
       │        │        │ (16<<1)|1    │         │         │
       └────────┴────────┴──────────────┴─────────┴─────────┘
       ▲ reference C, A                 ▲ reference viewed as B: the address of the hidden word
```

`kqvm_rtti_subobject_offset(derived, ancestor)` returns the offset of the first field of
an ancestor's sub-object; it is 8 when `derived == ancestor`. The caller subtracts 8 to
get the address of the view: the start of the object for the class itself and the
chain of first parents, the hidden word for a following parent. This is what `cast` to
a parent class returns (`L_CAST`, `kqvm_vm_self_view`), and the `self` of a method
inherited from a following parent ([08](08-classes.md)).

This walk is redone by `kqvm_rtti_class_size`, `kqvm_rtti_class_field_at_offset`,
`kqvm_rtti_own_field_offset`, `kqvm_rtti_field_offset_by_name`,
`kqvm_rtti_subobject_offset`, `kqvm_rtti_hidden_words`, and by the GC, compaction, the
serialiser and reflection: all go through `kqvm_rtti_place_parent` and must stay in
agreement with the toolchain's computation.

**A parent without an RTTI entry contributes nothing.** An actor class has as parent
the built-in class `Actor`, whose identifier is below 0x100 and which therefore has no
descriptor. All the functions above skip a parent for which `kqvm_rtti_get` returns
`NULL` or which is not a class, and `later` counts only the class parents already
placed. Without this test, `kqvm_rtti_class_size` returns 0 for that parent, `0 - 8u`
overflows to `0xFFFFFFF8`, and no field of the actor is found.

## 3.10 ENUM: a user type with primitive storage

An enum has an identifier ≥ 0x100, but its value is an `int32`. The RTTI keeps its
kind, its name and its members (`kqvm_rtti_set_enum_members`).

The RTTI-less functions of `types.h` take it for an 8-byte reference. The VM therefore
fixes the width **at the access points that have the RTTI**, and keeps the enum's tag
on the slot:

```mermaid
flowchart LR
    M["getf, geti, loadg, cast of a pointer<br/>kqvm_vm_load_typed"] -->|"reads 4 signed bytes<br/>(kqvm_vm_width_type)"| R["slot<br/>tag = enum id,<br/>sign-extended value"]
    R -->|"setf, seti, push, storeg<br/>kqvm_vm_store_typed"| W["writes 4 bytes"]
    R -->|"cast, enum source"| C["kqvm_cast_value:<br/>retagged INT32, ordinary conversion"]
    I["integer slot"] -->|"cast to the enum"| E["slot<br/>tag = enum id"]
```

Details:

- **An enum slot is not a reference.** The collector does not follow it
  (`kqvm_rtti_is_reference_field` is false for an enum): a negative value such as
  `Ordering.LESS` (-1) is never read as an address.
- **Reference `eq`/`ne`** (`EQR`/`NER`) compare two enums by their number.
- **`newobj d, E`** creates a 4-byte block and tags `d` as `pointer<E>`.
- **`cast` from an enum** covers every destination; to `string`, it gives the integer
  in decimal, never the symbolic name.
- **`cast` to an enum** accepts only a numeric, boolean, character or enum source:
  saturating conversion to `int32` (`kqvm_cpu_cast_value`), then tag = the enum's
  identifier.
- **`serialize`** encodes and decodes an enum on 4 bytes.

> **Trap: negative values.** Reading the 8 bytes of an enum back as a single unsigned
> number gives the right result for 0 and 1, and +4 294 967 295 for -1. An enum with a
> negative value (`Ordering.LESS = -1`) must always be decoded as 4 signed bytes.

### `cast` conversions between primitives

`cast` (`L_CAST`, `cpu.c`) itself widens an integer to a wider integer that keeps its
value (signed to signed, unsigned to any wider integer). The other numeric conversions
go through `kqvm_cpu_cast_value`, that is `kqvm_cast_value` (`runtime.c`), which first
retags its source (an enum becomes `INT32`, a `pointer<T>` becomes `ADDRESS`) and then
distinguishes three families:

| Source → destination | Effect |
| :--- | :--- |
| integer → integer of the same width, one signed, the other not | the bits are kept (two's complement): `cast<uint8>(-1)` is 255 (`kqvm_cast_bit_pair`) |
| integer → integer of a different width | saturating conversion (`kqvm_cast_int_to_int`) |
| float ↔ integer, **whatever the widths** | conversion of the value (truncation toward zero, saturating toward an integer) |

A float and an integer of the same width are **never** reinterpreted: every numeric
cast is a value conversion. The IEEE-754 bits of a float go through four `math`
natives: `float64_bits` (0x0024), `float64_from_bits` (0x0025), `float32_bits`
(0x0026), `float32_from_bits` (0x0027) ([13](13-natives.md)). A conversion that fails (a
string that does not read as a number) raises `TypeCastException` through the frame's
`try` entries (`RERAISE_UNCAUGHT_OR_END`).

## 3.11 Typedefs and ancestry

A typedef designates another type through `parent_type_ids[0]`. `kqvm_rtti_get_true`
follows the chain and returns the final **descriptor** (to read the structural kind:
`lang.rtti`, `serialize`); `kqvm_rtti_true_type_id` returns the final **identifier**, for
whoever stores it: an array created through `typedef X array<T,0>` carries in its
header the identifier of the array, not of the typedef. Both stop after 32 links.
Reading and writing a typed value also go through `kqvm_rtti_true_type_id`: a field
`typedef Id int32` is read on 4 bytes, and `cast` starts from the real type of its
source.

**A typedef to a type stored by value behaves as its target.** For
`typedef P struct Point`, `typedef Hue enum Color` or `typedef Id int32`, the RTTI facts
(by-value composite, enum, reference field, field size, size) are those of the target
(`kqvm_rtti_by_value_target`). A typedef to a reference (class, array, `map<K,V>`)
stays an 8-byte handle.

`kqvm_rtti_is_from(data, target)` is true if `data == target`, if both are the same
class under two identifiers (same name: the copy a `.kqd` brings of a class the program
also has, `kqvm_rtti_same_class`), or if one of the `parent_type_ids` of `data` is,
recursively: a single walk for inheritance and for typedefs.

## 3.12 Demangling names

The compiler adds at most **one** suffix to function and method names:
`_s<10 lowercase hex digits>` (signature key). `kqvm_rtti_demangle_name(name, out, cap)`
removes this suffix, or a `_<digits>` suffix (hand-written KQA), if present, otherwise
copies the name as is; it truncates without overflowing if `out` is too small.

```
"area_sc938c42c37"        →  "area"
"Point@area_sc938c42c37"  →  "Point@area"
"init_12"                 →  "init"
"total_sum"               →  "total_sum"     (suffix neither numeric nor s+10 hex)
"vec_2"                   →  "vec"           (indistinguishable from a suffix: truncated)
```

Only the **last** `_` is examined. Users: stack traces (`kqvm_vm_frames_at`),
`lang.rtti`, `lang.reflect`, the debugger. `kqvm_name_matches_hook` (`runtime.c`,
lifecycle methods of an actor) applies the same rule with its own code: keep them
aligned.

## 3.13 Invariants to preserve

- **A by-value composite occupies its slots, and the table of locals declares it.**
  Payload slots have no tag of their own: a composite local or temporary missing from
  the table of locals, or declared with a wrong live range, makes the collector read
  struct bytes as tags.
- **A variant lives in a slot as the value of its arm.** Never copy a variant as a
  slot composite (`kqvm_vm_is_composite_tag` excludes it): its slot would be tagged with
  the variant and no `cast` or `istype` would find the arm any more.
- **Never recognise a type by its name to change its semantics.** A record reached
  through its address is an ordinary tuple held under `pointer<tuple>`; the slot's tag
  carries the distinction, not the type's name.
- **`newobj` tags only with a registered type**: `T`, or its `pointer<T>` when that is
  registered. The VM does not make up type identifiers at run time; a `.kqd` import links only the pointers whose target is in
  its own range, because the facts of the other types are read by other threads.
- **An instruction does not carry the storage type: a table does.** A new memory
  access names an entry of the field table, the header of an array, the globals table
  or a pointer type, never a type guessed from the object.
- **Every field size goes through `kqvm_rtti_field_storage_size`.** Never
  `kqvm_primitive_size` (an enum is 8 there) nor `kqvm_rtti_type_size` (a class is the
  whole object there, a typedef to a reference 0). The GC, compaction, layout and
  `serialize` share this rule; a diverging copy shifts fields or makes bytes that are
  not addresses get traced.
- **Every parent placement goes through `kqvm_rtti_place_parent`**, and every function
  that descends the `parent_type_ids` of a class skips a parent without a class
  descriptor: otherwise the `size - 8u` arithmetic overflows on the `Actor` base, or a
  hidden word is not at the offset the toolchain computed.
- **A vtable word is even, a hidden word odd.** A new encoding of the first word of an
  object must keep bit 0 free.
- **An enum is read and written on 4 bytes.** A new path that reads, writes or converts
  a value of a user type with the RTTI in reach goes through `kqvm_vm_width_type` or
  `kqvm_rtti_field_storage_size`; an 8-byte write into an enum field overflows 4 bytes
  onto its neighbour.
- **Getters never fill the facts cache.** The table is shared by all actors, on several
  threads: only `kqvm_rtti_freeze` and `kqvm_rtti_compute_facts_range` write `facts`, and
  every `kqvm_rtti_set_*` resets `facts_valid` to 0.
- **The live ranges of locals are half-open** (`start ≤ pc < end`, in TEXT word
  indexes). The collector compares the `pc` of a suspended frame with the word of the
  call, not with the resumption word.

## 3.14 Fixed limits

- **Type identifiers**: 32 bits, as in the files. The program's type table has at most
  `KQVM_TYPE_TABLE_MAX` entries (2^20), and that is its default capacity
  (`KQVM_DYNLIB_PROGRAM_TYPE_TABLE`; `kqvm --type-table N` for fewer, 4096 at least); it
  does not move once the program is started. It costs only the entries written.
- **Fields, elements, arms, methods and parents of a type**: no fixed limit. The loader
  reads each list into a buffer allocated at the size the file announces
  (`kqvm_type_scratch`), refused at once if the remaining bytes cannot hold it
  (corrupted file).
- **A function**: at most 255 slots (`frame_size` and the slot of a local fit in one
  byte), 255 parameter records, 65 535 `K[]` constants and 65 535 `try` entries; the
  number of locals has no fixed limit.
- **Virtual methods of a hierarchy**: the list of slots grows as needed.
- **32 links** in a typedef chain.

## 3.15 Testing

| Test | What it covers |
|---|---|
| `tests/test_rtti_facts.c` | frozen facts identical to the computed answers, invalidated by any registration; typedef to a by-value type; offset of a field of a second parent; `kqvm_rtti_pointer_to`; table grown beyond its capacity |
| `tests/test_vm_objects.c` | objects and fields, by-value structs in the slots, arrays, strings, globals, on programs built in memory |
| `tests/test_vm_views.c` | multiple inheritance: hidden word, `cast` to a parent and back, virtual call through a view, `istype`/`isfrom` and `==` through a view |
| `tests/test_vm_loader.c` | reading the RTTI section of a `.kqx` built in memory, refusal of malformed files |

A layout error often faults much further on, when a misplaced byte ends up used as an
address: after any change of size or layout, rerun the conformance sweeps,
`bin/kqvm_gcstress` and `bin/kqvm_compactstress` ([19](19-tests.md)).
