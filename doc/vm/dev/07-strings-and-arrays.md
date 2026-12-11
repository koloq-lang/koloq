# 7. Strings and arrays

> **In short.** A string is a `STR_VALUE` heap block: a 4-byte length followed by the UTF-8
> bytes. An array is a block that starts with a small header; its elements follow the
> header (**INLINE** layout, fixed-size arrays) or live in a buffer the header designates
> (**INDIRECT** layout, dynamic arrays). A frame slot holds the address of the string or
> of the header: an array's header does not move when it grows, only its buffer changes.
> A struct or tuple element is stored **by value** in the array, and is copied between the
> array and the payload slots of a composite slot ([2.3](02-memory.md#23-the-frame-slot-kqvm_slot_t)).

| | |
|---|---|
| **Code** | `src/core/cpu.c` (blocks `L_NEWARR`, `L_LEN`, `L_CAP`, `L_GETI`, `L_SETI`, `L_APUSH`, `L_APOP`, `L_AINSERT`, `L_AREMOVE`, `L_ACLONE`, `L_ACOPY`, `L_AGETRANGE`, `L_ASETRANGE`, `L_AITEMADDR`, `L_AOWN`, `L_NEWSTR`, `L_SLEN`, `L_SSLICE`, `L_SCAT`, `L_SCMP`, `L_SGET`, `L_SSET`, `L_SCOPY`, `L_SMEM`, `L_EQR`, `L_LTS`, `L_LES`; `kqvm_vm_ref_equal`, `kqvm_vm_str_cmp`, `kqvm_vm_load_typed`, `kqvm_vm_store_typed`, `kqvm_vm_composite_to_slots`); `src/core/runtime.c` (`kqvm_string_bytes`, `kqvm_cpu_alloc_string_result`, `kqvm_cpu_utf8_byte_offset_cached`, `kqvm_cpu_utf8_codepoint_count_cached`, `kqvm_array_load`, `kqvm_array_create`, `kqvm_array_grow`, `kqvm_lang_equal`, natives `root_equals`, `root_array_index_of`); `src/core/deepcopy.c` (`kqvm_copy_arrays_in_value`, `kqvm_copy_arrays_in_elements`); `include/kqvm/cpu.h` (`kqvm_array_view_t`, `str_cache`, `len_cache`); `include/kqvm/rtti.h` (`KQVM_ARR_*`, `kqvm_rtti_array_read_header`, `kqvm_rtti_array_element_size`); `src/gc/trace.c` (`kqvm_gc_scan_array`) |
| **Prerequisites** | [02 Memory](02-memory.md), [03 Types and RTTI](03-types-and-rtti.md) (composites by value), [05 Execution](05-execution.md), [10 Allocator](10-allocator.md) |

---

## 7.1 Strings: `STR_VALUE`

```
 frame slot (tag STRING)
 ┌────────┬──────────────────┐
 │ STRING │ address ─────────┼──────────┐
 └────────┴──────────────────┘          ▼
        ┌─────────────────────────────┬──────────┬────────────────────────────┬───────┐
        │ block header (16 bytes)     │ length   │ UTF-8 bytes                │ slack │
        │ type_id = KQVM_TYPE_STR_VALUE│ u32      │ (length bytes, no NUL)     │       │
        └─────────────────────────────┴──────────┴────────────────────────────┴───────┘
                                      0          4
```

- The slot carries the tag `KQVM_TYPE_STRING` and the address of the payload. `STR_VALUE`
  is the type of the **block**, never that of a slot.
- A constant string is an entry of `K[]`: the loader stores it as a `STRING` slot that
  holds the absolute address of the constant in the POOL ([4.6](04-loading.md#46-the-function-table)).
  `loadk` copies it as is; no allocation.
- `kqvm_string_bytes(mem, addr, &len)` reads the length and returns the bytes. It goes
  through `kqvm_mem_ptr`: a constant string lives in the POOL, shared by all actors.
- `kqvm_string_bytes` never reads outside the string's region. Address 0 (the null
  reference, a string never assigned) reads as the empty string; so does a length that
  would run past the arena (or the shared globals). The function never returns `NULL`.
- `kqvm_cpu_alloc_string_result(cpu, bytes, len)` is the shared way to make a new string
  (instructions, casts, natives). It returns 0 if the heap is exhausted.
- Indexes are **code points**, not bytes.

## 7.2 The string instructions

A string is immutable: `str_cat`, `str_slice` and `cast` to `string` always allocate a new
block. Only the "reserve then fill" pair (`newstr`, then `str_set` or `str_copy`) writes
into an existing string, a buffer.

| Instruction | Block | Effect | Error |
|---|---|---|---|
| `newstr d, c` | `L_NEWSTR` | allocates a `STR_VALUE` block of `4 + R[c]` bytes, length 0; the capacity is then `payload_size - 4` | heap exhausted: compaction and replay (7.8) |
| `str_len d, s` | `L_SLEN` | length in code points, returned as `INT64` | — |
| `str_mem d, s` | `L_SMEM` | length in bytes, returned as `INT64` | — |
| `str_get d, s, i` | `L_SGET` | code point at index `R[i]` (negative: from the end), returned as `WCHAR` | out of bounds: `koloq_index_out_of_bounds_exception` |
| `str_slice d, s, from, to` | `L_SSLICE` | new string `[from, to)`; `to` is in the `iAx` extension word | out of bounds: `koloq_index_out_of_bounds_exception` |
| `str_cat d, a, b` | `L_SCAT` | new string, concatenation | heap exhausted: compaction and replay |
| `str_cmp d, a, b` | `L_SCMP` | text order: `-1`, `0` or `1`, as `INT32` | — |
| `str_set s, i, c` | `L_SSET` | writes the low **byte** of `R[c]` at byte `R[i]` of buffer `s`; an index beyond the length raises it to `i + 1` | index outside the capacity: fault |
| `str_copy d, s` | `L_SCOPY` | copies the bytes of `s` into buffer `d`, whose length becomes that of `s` | `s` does not fit in the capacity: fault |

`str_cat` and `str_slice` first copy the source bytes into a C buffer (`pal_alloc`), then
allocate: the allocation can collect or compact, and the source bytes would have moved.

**Comparisons.** The reference comparison instructions treat strings by their text:

| Instruction | On two strings |
|---|---|
| `eq`, `ne` (`EQR`, `NER`), `jeq`, `jne` (`JEQR`, `JNER`) | `kqvm_vm_ref_equal`: same address, or same length and same bytes. A `POOL` slot counts as a string. A null string is equal only to a null string (same address 0). |
| `lt`, `le` (`LTS`, `LES`) | `kqvm_vm_str_cmp`: `memcmp` on the common part, then the length. On valid UTF-8, this is code point order. |
| `str_cmp` | the same order, returned as `-1`, `0`, `1`. |

On two references that are not strings, `EQR` compares the addresses, then, for two class
objects, their object starts (`kqvm_heap_object_start`): a view and its object are the same
object ([8.2](08-classes.md#82-multiple-inheritance-views)). The integer comparisons (`EQI`…) are never used for
strings.

**Position caches.** Finding the byte of code point `i` costs O(i). Walking a string by
index would therefore be O(n²). The CPU keeps caches, shared by `str_get`, `str_slice`,
`str_len` and `len`:

| Cache (`kqvm_cpu_t`) | Contents | Used by |
|---|---|---|
| `str_cache[8]` | `{addr, index, byte_off, anchor_index[4], anchor_off[4], gc_epoch}`, fully associative | `kqvm_cpu_utf8_byte_offset_cached`: an index greater than or equal to the last one resolved starts again from `byte_off`; a lower index starts again from the nearest anchor below. A missed entry replaces the one with the smallest `byte_off`, the cheapest to rebuild. |
| `len_cache[4]` | `{addr, value, gc_epoch}` | `kqvm_cpu_utf8_codepoint_count_cached`: the length in code points. Same replacement rule (the smallest length). |

Both are indexed by address (`addr` 0 = empty entry) and validate themselves: an entry is
used only if its **GC epoch** is the current epoch (`kqvm_cpu_gc_epoch`: the sum of the
collection counters and of `compaction_count`), because a collection or a compaction can
give the same address to another string. A cache miss falls back to the full walk: it
never returns a wrong offset.

`str_set` and `str_copy` rewrite a buffer **without** touching these caches: no function
removes the entry of an address. A buffer whose length or an index has already been asked
for, then rewritten with no collection in between, returns a stale value. Compiled code
reads a buffer once it is filled.

## 7.3 Arrays: the two layouts

`kqvm_array_create(cpu, array_type, size, capacity, is_dynamic, &out)` chooses the layout:
**INLINE** for a fixed array (`array<T,N>`, N > 0), **INDIRECT** for a dynamic array
(`array<T,0>`). The block carries `type_id` = the array type, typedef resolved.

```
INLINE  (16-byte header, KQVM_ARR_INLINE_HEADER_SIZE)

 +0        +4         +8         +12   +13   +16
 ┌─────────┬──────────┬──────────┬─────┬─────┬──────┬──────────┬──────────┬─────
 │ size    │ capacity │ type     │ dyn │ lay │ (pad-│ elem. 0  │ elem. 1  │ …
 │ u32     │ u32      │ u32      │ =0  │ =0  │ ding)│          │          │
 └─────────┴──────────┴──────────┴─────┴─────┴──────┴──────────┴──────────┴─────
                                                    ▲ elements_off = header + 16


INDIRECT  (24-byte header, KQVM_ARR_INDIRECT_HEADER_SIZE)

 +0        +4         +8         +12   +13   +14    +16                  +24
 ┌─────────┬──────────┬──────────┬─────┬─────┬──────┬────────────────────┬──────────────────┐
 │ size    │ capacity │ type     │ dyn │ lay │ (pad-│ elements ptr (u64) │ initial buffer   │
 │ u32     │ u32      │ u32      │ =1  │ =1  │ ding)│                    │ capacity elems   │
 └─────────┴──────────┴──────────┴─────┴─────┴──────┴─────────┬──────────┴──────────────────┘
                                                              │  at creation: header + 24
                                                              │  after a growth:
                                                              ▼
                                   ┌────────────────────┬──────────┬──────────┬─────
                                   │ block header        │ elem. 0  │ elem. 1  │ …
                                   │ type_id = type of   │          │          │
                                   │ the ELEMENT         │          │          │
                                   └────────────────────┴──────────┴──────────┴─────
```

| Field | Constant | Contents |
|---|---|---|
| `size` | `KQVM_ARR_OFF_SIZE` (0) | live elements |
| `capacity` | `KQVM_ARR_OFF_CAPACITY` (4) | allocated places |
| `type` | `KQVM_ARR_OFF_TYPE_ID` (8) | identifier of the array type, **on 32 bits**, typedef already resolved |
| `is_dynamic` | `KQVM_ARR_OFF_IS_DYNAMIC` (12) | 1 for a dynamic array |
| `layout` | `KQVM_ARR_OFF_LAYOUT` (13) | `KQVM_ARR_LAYOUT_INLINE` (0) or `_INDIRECT` (1); this is the field readers read |
| `elements ptr` | `KQVM_ARR_OFF_ELEMENTS_PTR` (16) | INDIRECT only: address of element 0 |

An INDIRECT array is born with its elements **in the same block**, just after the header:
a single allocation, nothing to root separately. Even with capacity 0, it reserves one
element place. An INLINE array has `size` = `capacity` from its creation; it never moves
and never grows.

**Size of an element**: `kqvm_rtti_array_element_size`.

| Element type | Stored as | Size |
|---|---|---|
| struct, tuple, variant (composite by value) | its bytes, in place | its full size (`kqvm_rtti_type_size`) |
| primitive, enum, typedef to a primitive | its value | that of the primitive |
| class, array, string, map… | a reference | 8 bytes |

```
 array<Point, 0> with Point : struct { x: int32, y: int32 }      elem_size = 8

 elements_off ─►┌───────┬───────┬───────┬───────┬───────┬───────┬────
                │ x = 1 │ y = 2 │ x = 3 │ y = 4 │ x = 5 │ y = 6 │ …
                └───────┴───────┴───────┴───────┴───────┴───────┴────
                 element 0       element 1       element 2

 array<string, 0>                                                elem_size = 8

 elements_off ─►┌───────────────┬───────────────┬────
                │ address ──► STR_VALUE         │ …
                └───────────────┴───────────────┴────
```

## 7.4 Reading an array: `kqvm_array_view_t`

Every block that touches the elements calls `kqvm_array_load(cpu, header, &view)` (through
the macro `ARRAY_VIEW_OR_FAULT` in `cpu.c`), which fills in:

| Field | Contents |
|---|---|
| `size`, `capacity` | read from the header |
| `array_type` | array type, typedef resolved (`kqvm_rtti_true_type_id`) |
| `element_type`, `elem_size` | taken from the RTTI of the array type |
| `elements_off` | `header + 16` (INLINE, `KQVM_ARR_INLINE_HEADER_SIZE`) or the pointer at `+16` (INDIRECT) |
| `is_indirect` | `layout == KQVM_ARR_LAYOUT_INDIRECT` |

Element `i` is at `elements_off + i × elem_size`. `kqvm_array_load` returns 0, and the block
then faults, if:

- the handle is 0 or the header lies outside the arena;
- the type is not a known array or the element size is 0;
- `size` exceeds `capacity`, or the `capacity` places lie outside the arena.

Before the view, `len`, `cap`, `geti`, `seti`, `push` and `pop` test for a null handle and
throw `koloq_null_pointer_exception`; the other array instructions fault on a null handle.
The GC and the compaction, which do not need a `kqvm_cpu_t`, use the equivalent
`kqvm_rtti_array_read_header` (`kqvm_array_header_view_t`), without bounds checks.

> **Trap.** A view is a snapshot. After any allocation that can collect or compact,
> `elements_off` may be stale: the view must be reloaded (`kqvm_array_load`) before an
> element offset is used again. `aclone`, `aown` and `getrange` reload the view of the
> source **and** that of the new array after the allocation.

## 7.5 Growth

```mermaid
flowchart LR
    P["push / insert<br/>size = capacity"] --> G["kqvm_array_grow"]
    G --> I{"INDIRECT array?"}
    I -->|no| F(["return 0: fault"])
    I -->|yes| A["kqvm_cpu_heap_alloc<br/>capacity × 2 (8 if 0);<br/>otherwise capacity + max(capacity/4, 8)"]
    A --> R["read the element pointer again<br/>(a compaction may have moved it)"]
    R --> M["copy the size elements"]
    M --> W["write elements ptr and capacity<br/>into the header"]
```

Before and after a growth from 2 to 4 places:

```
 before                                     after
 ┌─────────────┬──────┬───────────┐        ┌─────────────┬──────┬───────────┐
 │ size=2 cap=2│ ptr ─┼─► e0 │ e1 │        │ size=2 cap=4│ ptr  │ e0 │ e1   │ ← dead area
 └─────────────┴──────┴───────────┘        └─────────────┴──┬───┴───────────┘
   header              initial buffer        same address   ▼
                                                           ┌────┬────┬────┬────┐
                                                           │ e0 │ e1 │    │    │ new block
                                                           └────┴────┴────┴────┘
```

- The header does not move; only the pointer at `+16` changes.
- The capacity doubles (8 from 0). If the doubled block does not find room, even after the
  collections, `kqvm_array_grow` tries a second, more modest size,
  `capacity + max(capacity / 4, 8)`, and then clears the exhaustion the first attempt had
  reported.
- The old buffer is not freed: if it was separate, it becomes garbage for the next
  collection; if it was the initial buffer, it stays as a dead area of the header's block.
- `kqvm_array_grow` refuses an INLINE array (return 0): its elements are in the header's
  block. `push` and `insert` fault on a fixed array before even trying.
- If the allocation fails, `kqvm_array_grow` returns 0 without touching the header, and the
  block goes through `COMPACT_RETRY_OR_FAULT` (7.8).
- Only `push` and `insert` make an array grow. `acopy` and `setrange` write into the
  existing capacity and fault if it is not enough.

`kqvm_heap_try_grow` ([10.7](10-allocator.md#107-growing-in-place-kqvm_heap_try_grow)) is not used: growth always allocates a
new buffer.

## 7.6 The array instructions

All are of form iABC, and `getrange`, `setrange` also read an `iAx` extension word;
the slots `A`, `B`, `C` are those of the current window
([5.2](05-execution.md#52-the-instruction-word)).

| Instruction | Block | Effect | Error |
|---|---|---|---|
| `newarr d, t, n` | `L_NEWARR` | `K[B]` names the **array type**; `size` = `R[C]`, or the type's `fixed_size` when `C` is 0. A dynamic array receives capacity `max(size, 4)` | type that is not an array, negative size: fault |
| `len d, a` | `L_LEN` | `size`, as `INT64`; on a string, its length in code points | null handle: `koloq_null_pointer_exception` |
| `cap d, a` | `L_CAP` | `capacity`, as `INT64` | same |
| `geti d, a, i` | `L_GETI` | reads element `R[i]` into `R[d]` (7.7) | null handle; out of bounds: `koloq_index_out_of_bounds_exception` with the index and the length |
| `seti a, i, v` | `L_SETI` | writes `R[v]` into element `R[i]` | same |
| `push a, v` | `L_APUSH` | appends at the end, grows if full; `size` increases only once the element is written | null handle; fixed array: fault |
| `pop d, a` | `L_APOP` | removes the last element and returns it in `R[d]` | null handle; empty: `koloq_index_out_of_bounds_exception` |
| `insert a, i, v` | `L_AINSERT` | inserts at `i` (0 ≤ i ≤ size), shifts to the right | INLINE or out of bounds: fault |
| `remove a, i` | `L_AREMOVE` | removes at `i` (0 ≤ i < size), shifts to the left | INLINE or out of bounds: fault |
| `aclone d, s` | `L_ACLONE` | new array, same `size`, `capacity` and layout; copies the element bytes | fault |
| `acopy d, s` | `L_ACOPY` | copies the elements of `s` into `d`, whose `size` becomes that of `s` | different element types or insufficient capacity of `d`: fault |
| `getrange d, a, from, to` | `L_AGETRANGE` | new **dynamic** array `[from, to)`, even from a fixed source (`kqvm_find_dynamic_array_type`); `to` in the `iAx` word | outside `0 ≤ from ≤ to ≤ size`: `koloq_index_out_of_bounds_exception` |
| `setrange a, from, to, s` | `L_ASETRANGE` | copies the first `to - from` elements of `s` into `a[from, to)`; `s` in the `iAx` word | out of bounds, `s` too short, different element types: fault |
| `itemaddr d, a, i` | `L_AITEMADDR` | address of element `i`, tagged `INTERIOR` (7.7) | as `geti`: null array, index out of bounds |
| `aown d` | `L_AOWN` | the arrays that `R[d]` holds become its own (7.6 bis) | fault |

**Equality.** `EQR` compares two arrays by **reference**. The language's equality compares
the contents: the compiler translates `==` on two arrays into the native `root_equals`, and
`contains` / `index_of` into `root_array_index_of` (called from `__koloq_array_index_of` of
the base library). These natives receive their arguments through the native adapter
([6.6](06-calls.md#66-natives-the-adapter)):

| Native | Role |
|---|---|
| `root_equals(a, b)` | `==` on two arrays, two structs, two tuples. Each operand is read according to the tag of its slot: a composite at its real width, an array or a string by its handle. |
| `root_array_index_of(a, v)` | index of the first element equal to the value stored at address `v`, or -1. |

Both apply `kqvm_lang_equal`:

- **strings**: by their text; a null string is equal only to another null string;
- **arrays** (`kqvm_arrays_structurally_equal`): same `size` and same `elem_size`, then
  element by element; strings by their text, nested arrays recursively, tuple or struct
  elements field by field, the rest byte by byte;
- **tuples and structs** (`kqvm_composites_structurally_equal`): field by field. The offsets
  come from the RTTI (`kqvm_rtti_own_field_offset`); a string field is compared by its text,
  an array field by its elements, an inline tuple or struct by its own fields, the rest
  (variant included) by its bytes;
- **numbers**: by value; a negative signed integer is equal to no unsigned one.

The recursion depth is bounded at 16.

The deep copy of an array is not `aclone` but `clone` (`L_CLONE`, `src/core/deepcopy.c`,
[2.8](02-memory.md#28-clone-the-deep-copy)).

## 7.6 bis Copying a value copies its arrays

An array is a value wherever it is (language specification, 3.1). **Writing a value copies
every array it contains**: an array of arrays, an array field of a struct or a tuple, the
active member of a variant, at any depth, through other composites by value. A class
instance, a map, a string it contains stay **shared**.

The VM copies nothing on its own: `move`, `seti`, `push`, `setf` copy bytes or a reference.
The compiler emits `aown` on the value before writing it into a variable, a field, an
element or a map (`own_in_place`, `own_arrays` in `kqtc.codegen.expr`), unless the value
has just been built or its type contains no array. An argument is not copied: a parameter
shares, and a `var` parameter modifies the original.

`aown d` (`L_AOWN`):

| `R[d]` holds | Effect |
|---|---|
| a struct or a tuple by value (composite tag, bytes in the payload slots) | `kqvm_copy_arrays_in_value` on the payload: each contained array is replaced by its copy, in place |
| an array | a copy of capacity `size` (same layout), its element bytes copied, then `kqvm_copy_arrays_in_elements` on the copy; the slot receives the copy |
| anything else | nothing |

**The cost for other types.** The `holds_arrays` fact of `kqvm_type_facts_t`
(`kqvm_rtti_holds_arrays`, computed when the RTTI is frozen) says whether a composite
contains an array. The compiler emits `aown` only in that case, and the walk stops at once
on a type that contains none.

**The walk** (`deepcopy.c`). It follows only arrays. An array cannot contain itself through
structs, tuples and variants: the walk is a tree shaped by the **types**, with no `seen`
table and no cycle detection. The recursion is bounded by the depth of the declarations
(`KQVM_COPY_MAX_TYPE_DEPTH`, 32): beyond it, `KQVM_ARRCOPY_TOO_DEEP`, and `aown` faults.

**Heap full in the middle of a copy.** Collections are suspended during the walk
(`gc_suspended`): the copies are held only by the value under construction. A failure
(`KQVM_ARRCOPY_HEAP`) triggers a full collection (`kqvm_vm_collect`) then a second attempt;
if that fails again, `COMPACT_RETRY_OR_FAULT` compacts and replays the instruction. On a
composite, the fields already replaced are replaced a second time on replay: a copy of a
copy, with no visible effect. On an array, the slot already holds the first-level copy,
whose elements are copied again. Tests: `vmlang/340_copy_copies_nested_arrays`, and
`vmlang/small_heap`.

## 7.7 Composite elements: payload slots

A struct or tuple element does not fit in the 8 value bytes of a slot. It travels between
the array and a composite slot: the tag slot, then `⌈width / 16⌉` payload slots that carry
its bytes ([2.3](02-memory.md#23-the-frame-slot-kqvm_slot_t)).

| Direction | Instructions | Composite element by value |
|---|---|---|
| read | `geti`, `pop` | `kqvm_vm_composite_to_slots`: slot tag = element type, bytes copied into the slots that follow `R[d]` |
| write | `seti`, `push`, `insert` | `elem_size` bytes copied from the slots that follow `R[v]` |
| address of an element | `itemaddr` | `R[d]` = address of the element, tag `INTERIOR` |

A scalar or reference element goes through `kqvm_vm_load_typed` / `kqvm_vm_store_typed`,
which read and write at the width of the element type: an enum on 4 bytes, a float
converted to the storage width, a variant through its arm. A variant element is its arm's
tag (4 bytes), then the arm's value; a struct or a tuple an element holds is read into a
block of its own, the slot a `pointer<T>` to it (`kqvm_vm_load_variant`): the value read
stays what it was when the array is written, and the collector sees an object's start.

**A variant element read where it is.** A loop over an array of a variant whose block
begins with a `match` on its variable, which nothing else in the block names and none of
whose branches has a guard, does not copy the element: the compiler reads it by its address.

```
    itemaddr p, xs, i                 ; p = {INTERIOR, address of xs[i]}
    mov      t, (int32) [p + 0]       ; the arm's tag, read once
    jeq      t, k1, L_circle          ; against each tested member's tag
    ...
L_circle:
    mov      c, (Circle) [p + 4]      ; the arm's value into slots of its own: a copy
    mov      (int32) p, 0             ; the address no longer held
```

Between `itemaddr` and the branch's copy only comparisons run: no allocation, no call, no
write. The branch reads its copy, so writing or replacing the array there leaves it as it
was; the address is dropped before the branch's code runs. On `bench_variant_read`, 12
million reads of which 8 million go this way, the user time went from 1.07 s to 0.66 s.

Example, with `Point : struct { x: int32, y: int32 }`, `pts` an `array<Point, 0>`, `p` a
`Point` variable (slots `p`, `p+1`):

```
    push     pts, p          ; copies the 8 bytes of slot p+1 into the buffer
    geti     r5, pts, r4     ; r5 = tag slot Point, r6 = its 8 bytes
    itemaddr r7, pts, r4     ; r7 = {INTERIOR, address of pts[r4]}
```

**`itemaddr` and the GC.** The returned address is inside a block: it is not the start of
an object. The slot carries the tag `KQVM_TYPE_INTERIOR`. The collector does not follow it:
the array must stay held by another slot (the variable that carries it). The compaction,
for its part, moves the address with its block ([12](12-compaction.md)).

## 7.8 Allocation and replay

The instructions that allocate (`newarr`, `push`, `insert`, `aclone`, `getrange`, `aown`,
`newstr`, `str_cat`, `str_slice`) first synchronise the frame state (`SYNC`,
[5.7](05-execution.md#57-safe-points)): a collection sees up-to-date slots. If the allocation fails
after the collections, `COMPACT_RETRY_OR_FAULT(words)` compacts the heap and replays the
instruction from its first word (2 for `getrange` and `str_slice`, which have an extension
word); a third failure in a row at the same instruction faults (heap exhausted). A replayed
instruction has written nothing before its allocation: `push` increases `size` only after
the write, `insert` shifts after the growth. Details in
[12.6](12-compaction.md#126-when-compaction-runs).

## 7.9 What the GC sees

`kqvm_gc_scan_array` (`src/gc/trace.c`):

```mermaid
flowchart TB
    S(["marked array"]) --> L{"layout"}
    L -->|INLINE| E["elements in the block already marked"]
    L -->|INDIRECT| B{"elements ptr = header + 24?"}
    B -->|yes| E
    B -->|no| T["mark the separate buffer<br/>without walking it<br/>(kqvm_gc_try_mark_header)"]
    T --> E
    E --> M["mark each element from 0 to size - 1<br/>according to the element type"]
```

- The separate buffer is marked **without being walked**: its header carries the element
  type, and walking it as an object of that type would read garbage.
- Each element of `[0, size)` is marked according to its type: a reference is followed, an
  inline struct is walked field by field. Places beyond `size` are not traced.

The compaction treats the buffer as an `is_buffer` block, walked only through its array
([12.4](12-compaction.md#124-heap-slots-precise-or-ambiguous)). Details of the tracer in
[chapter 11](11-garbage-collector.md#114-marking).

## 7.10 Invariants to preserve

- **An array's header never moves**; only the buffer of an INDIRECT array is replaced.
  Any code that keeps an array keeps the header.
- **Reload the view after any allocation** that can collect or compact, that of the source
  as well as that of the new array.
- **Synchronise the frame before allocating** (`SYNC`): the root walk reads the slots from
  `vm->base` and `vm->pc`.
- **An instruction that can be replayed writes nothing before its allocation**: the replay
  after compaction starts again from its first word.
- **A composite element is copied between the array and the payload slots**, at width
  `elem_size`; never through the 8 value bytes of a slot.
- **An element address is `INTERIOR`.** The collector does not follow it: the array must
  be held elsewhere while it is in use.
- **The element buffer is allocated with the element type**, never as an array: the tracer
  and the compaction depend on it.
- **A new array producer goes through `kqvm_array_create`**: it resolves typedefs and
  stores the resolved type in the header.
- **Only an INDIRECT array grows.** `kqvm_array_grow` refuses an INLINE array: writing a
  pointer at `+16` would land in the middle of its elements.
- **Never write to the address returned by an allocation without testing for 0.** Address
  0 is the start of DATA/POOL: the write would corrupt constants, and the fault would show
  up much further on.
- **A live string does not change**, except a buffer during its construction by `newstr`
  then `str_set` / `str_copy`; the position caches do not know about these writes.
- **Text is compared by `EQR`/`LTS`/`str_cmp`, the contents of an array or a composite by
  `kqvm_lang_equal`.** `EQR` stays a comparison by reference for arrays and objects.

## 7.11 Testing

| Test | What it covers |
|---|---|
| `tests/test_vm_objects.c` | arrays (creation, `push` and growth, 12-byte struct elements in the payload slots), strings, globals, natives through the adapter, on hand-written programs |
| `tests/test_vm_gc.c` (and its builds `_stress`, `_compactstress`, `_asan`) | arrays and strings across collections and compaction |
| conformance programs `03_string`, `04_array`, `340_copy_copies_nested_arrays` (`tests/vm/lang/programs`) | string and array instructions on compiled code |
| `bin/kqvm_gcstress`, `bin/kqvm_compactstress` | stale offsets after an allocation ([11.9](11-garbage-collector.md#119-testing-the-collector), [12.9](12-compaction.md#129-testing-and-measuring)) |
