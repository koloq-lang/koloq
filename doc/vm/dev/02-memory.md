# 2. Memory and values

> **In short.** All the memory a Koloq program can address lives in an **arena**: a
> single C buffer, addressed by **byte offset**, never by C pointer. It holds the globals
> (DATA, POOL, BSS), the region of the `.kqd` libraries, the heap and the stack region.
> Each actor has its own arena (heap and stack) but shares the root's globals. The
> program works in 16-byte **slots** (`kqvm_slot_t`: a type tag and 8 bytes of value),
> stored in the stack region; a struct or a tuple by value occupies a tag slot there,
> followed by its bytes. The runtime (natives, copies, transfers between actors) handles
> `kqvm_val_t` values, the same tag-value pair in another form. Heap objects carry a
> header, and every memory read or write knows the type of what it touches.

| | |
|---|---|
| **Code** | `include/kqvm/memory.h`, `include/kqvm/types.h`, `include/kqvm/vm.h` (`kqvm_slot_t`), `src/core/memory.c`, `src/core/value.c`, `src/core/loader.c` (`kqvm_mem_arena_init`), `src/core/cpu.c` (`kqvm_vm_init_common`, `kqvm_vm_load_typed`, `kqvm_vm_store_typed`, `kqvm_vm_composite_to_slots`, `kqvm_vm_call_native`), `src/core/runtime.c` (`kqvm_actor_import_global`, `kqvm_string_bytes`), `src/core/deepcopy.c` |
| **Prerequisites** | [01 Overview](01-overview.md) |

---

## 2.1 The arena

`kqvm_mem_arena_init` (`loader.c`), called by the loader, **reserves** the arena in one go
(`pal_mem_reserve`) and lays the segments end to end. Its pages are **committed** only
as they are used: see 2.1.1.

```
offset 0                                                                      mem->size
├── DATA ──┼── POOL ──┼── BSS ──┼── DYNLIB ──┼── FROZEN ──┼──── HEAP ────┼── STACK ──┤
 constants  string    mutable    globals      frozen       heap objects   window
 (DATA)     literals  globals    of the .kqd  values (2.11) (alloc., GC)   slots (2.4)
▲                                                         ▲              ▲           ▲
data_base = 0                                             heap_base      stack_base  stack_top
└───────────── globals, shared by the actors ─────────────┘
```

| `kqvm_mem_t` field | Value |
|---|---|
| `data_base` | always 0; the first 16 bytes are the null address guard |
| `pool_base`, `bss_base`, `dynlib_base` | each starts where the previous one ends |
| `dynlib_size` | `kqvm_dynlib_region_size()`: `--dynlib-size`, else `KQVM_DYNLIB_DEFAULT_REGION_SIZE` (1 MiB, 0 when `KQVM_ENABLE_DYNLIB` is 0) |
| `heap_base` | end of the frozen region (2.11), or of the DYNLIB region without it; `heap_size` = `--heap-size`, else `KOLOQ_VM_HEAP_SIZE`, else what the `.kqx` declares, else 1 MiB (a size given at run time wins, smaller than the declared one too) |
| `heap_used` | bytes already carved into blocks from `heap_base` (live **or** free), not the live bytes |
| `heap_committed` | heap bytes already committed from `heap_base`: always `>= heap_used`, never goes down (2.1.1) |
| `stack_base`, `stack_top` | `heap_base + heap_size`, then `+ stack_size` (the larger of the `.kqx`'s and `--stack-size`, else `KOLOQ_VM_STACK_SIZE`, else 1 MiB) |
| `stack_limit` | `stack_base` plus a guard of 1024 bytes, or of one eighth of the region if it is smaller (`kqvm_stack_limit_for`). Computed, but the VM does not read it: overflow is checked on the callee's window ([6.5](06-calls.md#65-overflow)) |
| `block_starts`, `block_starts_size` | object-start table, **checking builds only** (`KQVM_HEAP_VALIDATE`): one bit per 16-byte chunk of the heap ([10](10-allocator.md)) |
| `free_list_heads[64]`, `gc` | state of the allocator ([10](10-allocator.md)) and of the GC ([11](11-garbage-collector.md)) |
| `globals` | view on the shared globals (2.7) |
| `frozen_base`, `frozen_size` | the frozen region (2.11): after DYNLIB, aligned on 64 KiB (`KQVM_FROZEN_ALIGN`), `--frozen-size` (64 MiB by default); reserved, never committed in advance |
| `shared_below` | below this address, an object is in `globals->buf` (`kqvm_obj_at`): an actor's `heap_base`, 0 for the root, whose buffer holds this range |
| `unreserved_below` | an actor's arena does not reserve `[0, heap_base)`: `buf` is its reservation moved back by that much; 0 for the root (2.11) |

The code (TEXT) is not in the arena: the loader stores it in a separate array of words
([04.4](04-loading.md#44-text-words)). A program can neither read nor write it as data.

### 2.1.1 Reserve, then commit

An arena is a **reserved** address space whose pages are **committed** (made usable) as
needed. Three PAL functions:

| function | POSIX | Windows |
|---|---|---|
| `pal_mem_reserve(size)` | `calloc` | `VirtualAlloc(MEM_RESERVE)` |
| `pal_mem_commit(base, off, size)` | nothing (returns 1) | `VirtualAlloc(MEM_COMMIT)` on the range |
| `pal_mem_release(base, size)` | `free` | `VirtualFree(MEM_RELEASE)` |

**Why.** POSIX overcommits: a 256 MB `calloc` costs only the pages touched. Windows does
not overcommit: committed memory is charged at once against RAM + page file. Yet **each
actor receives a heap of the size of its creator's**: committed in full, the heaps of a
few hundred actors would exceed the machine's memory without a single byte of them
being used.

```
          committed at setup                   committed in 1 MiB chunks            committed at
          (root arena only)                    when heap_used goes past it          setup
        ┌──────────────────────────────┬──────────────────┬───────────────────────┬──────────────┐
        │ DATA │ POOL │ BSS │ DYNLIB   │ committed heap   │ reserved heap, unused │ STACK        │
        └──────────────────────────────┴──────────────────┴───────────────────────┴──────────────┘
        0                              heap_base          heap_base+heap_committed stack_base
```

**Who commits what**:

- **The fixed zones**, at arena setup:
  - `kqvm_mem_arena_init` commits the globals (DATA, POOL, BSS, DYNLIB) **before**
    copying DATA and POOL into them, then the stack region;
  - `kqvm_mem_init` / `kqvm_mem_init_shared` commit the stack region
    (`kqvm_mem_commit_fixed`);
  - the prefix `[0, heap_base)` of an actor's arena is never read (2.7): it is never
    committed.
- **The heap** commits itself, in 1 MiB chunks (`KQVM_MEM_COMMIT_CHUNK`), as soon as
  extension from the top ([10](10-allocator.md)) goes past `heap_committed`
  (`kqvm_mem_commit_heap`). This is the only place where the heap grows. A compaction
  ([12](12-compaction.md)) lowers `heap_used`, never `heap_committed`.
- **A refused commit** (system out of memory) is treated as an exhausted heap:
  `kqvm_heap_alloc` returns 0.

**What this guarantees**:

- **Fresh pages are zero.** A freshly committed page is zero, like a `calloc` page. The
  allocator relies on extension memory being already zero.
- **Loud fault.** Touching a page never committed causes an immediate access fault,
  never a wrong result.
- **Rule for anyone laying out an arena by hand** (a test that simulates globals, for
  example): commit the bytes written directly yourself, with `kqvm_mem_commit_fixed`. On
  POSIX the call does nothing.

### 2.1.2 Offsets, and address 0

**Why offsets.** A Koloq value never contains a C pointer. An address has the same
meaning in all actors for the globals, and compaction can move an object by rewriting
offsets ([12](12-compaction.md)). The conversion to a C pointer happens at the last
moment (`mem->buf + addr`, or `kqvm_mem_ptr`, see 2.7).

**Slots themselves have an address.** They are in the arena's stack region: the address
of a slot is `(uint8_t*)slot - mem->buf` (`kqvm_vm_slot_addr`). This is what lets `lea`
return the address of the fields of a struct stored in slots, the collector trace that
struct as an in-place composite, and compaction rewrite the slots like any other memory.

**Address 0 is never data.** The linker reserves the first 16 bytes of the DATA section
of every `.kqx` (`NULL_GUARD` in `kqtc.linker.link`): no global, no pool string starts
there. `kqvm_heap_alloc` returns the offset of the payload, that is at least
`heap_base + 16`, or 0 on exhaustion. 0 is therefore the **null reference** of every
type: a string never assigned, a `nil` pointer, a class or struct field left at zero, a
null function value.

- A string at address 0 reads as the **empty string**: `kqvm_string_bytes` returns a
  length of 0. This is the zero value of strings the language promises.
- An array handle at 0 is refused by `kqvm_array_load`: a clean fault, never a read
  through it ([07](07-strings-and-arrays.md)). The array instructions test 0 first:
  `len`, `cap`, `geti`, `seti`, `push` and `pop` of a null array raise
  `NullPointerException`.
- **An access through a null reference raises `NullPointerException`**
  (`koloq_null_pointer_exception`): `getf` and `setf` of a null object, `callm` on a null
  `self`, `throw` of a null reference, reading a null pointer by `cast`. The
  extension-word forms `getfx` and `setfx` fault.
- A **function reference** is never 0: it carries bit 60 (`KQVM_FNREF`,
  [6.9](06-calls.md#69-function-references-and-modules)). `callr` on 0 raises `NullPointerException` instead of
  calling function 0 of module 0.

> **Trap.** After an allocation failure, never write at the returned address:
> `buf + 0` is the start of DATA, and the write would corrupt constants in a way that
> would show only much later.

## 2.2 `kqvm_val_t`: the runtime's value

The shared runtime (natives, syscalls, deep copy, transfers between actors, memory
codec) passes values as a `kqvm_val_t`:

```c
typedef struct kqvm_val {
    kqvm_type_id_t tag;          /* uint16_t */
    union { int64_t i64; uint64_t u64; double f64; float f32; } as;
} kqvm_val_t;                    /* 16 bytes */
```

The `tag` is a **real type identifier**, not a category: these are the same numbers as
in the RTTI table, in the `K[]` constants and in a slot's tag.

| `tag` | Kind | Contents | As a GC root |
|---|---|---|---|
| 0–11, 16 | numeric primitives, `bool`, `char`, `wchar` | the value, sign- or zero-extended | ignored |
| 12 `STRING` | string | address of the `STR_VALUE` block, or of a pool constant | traced |
| 13 `STR_VALUE` | kind of heap block, **never** a value tag: read, it becomes `STRING` + the block's address | | |
| 14 `POOL` | pool constant. The loader retags as `STRING` a `K[]` constant of this type, and a global typed `POOL` | offset | ignored |
| 15 `ADDRESS` | address without a type: a slot, a global (`lea`, `leag`), a function reference, the `self` of an actor message, what a native returns without a type | offset or reference | **opaque** in a slot: never traced |
| 17 `ACTOR_REF`, 18 `FUTURE` | actor identifier, future identifier | opaque identifier, not an address | ignored |
| 19 `INTERIOR` | address **inside** an object: `itemaddr` | offset | never a root: the object is held by the slot that holds the array; the compactor moves it with its block |
| 20 `OBJREF` | reference to the **start** of a heap object held by the VM's C code: the temporary root a native puts in its reply slot (reflection, FFI, `map`) | offset | traced through the object's header, whatever its type |
| 255 `NONE` | no value | nothing | ignored |
| ≥ `0x100` | user type (class, array, `pointer<T>`…) | an 8-byte **address**, or an identifier for a `future<T>` and an actor class | traced according to the type |

`INTERIOR` and `OBJREF` exist only at run time: no compiler emits them, no file contains
them.

**No NaN-boxing.** Koloq has real 64-bit integers (hashes, timestamps, sizes) that a
48-bit payload would truncate.

**The codec** lives in `types.h`: `kqvm_val_decode(type, src)` reads
`kqvm_primitive_size(type)` little-endian bytes with sign extension, `kqvm_val_encode`
writes them back. All typed memory reads and writes go through them (2.6).

**From a slot to a `kqvm_val_t`.** `kqvm_vm_val_of` and `kqvm_vm_slot_of` (`cpu.c`) convert
one into the other. The only difference in contents is `float32`: a slot keeps it widened
to `double`, a `kqvm_val_t` as a `float`. A composite by value has no `kqvm_val_t` form of
its own: the runtime receives it **by the address of its bytes**, tagged with its type
(2.3).

## 2.3 The frame slot: `kqvm_slot_t`

```c
typedef struct kqvm_slot {
    uint32_t tag;             /* a type identifier */
    uint32_t aux;             /* unused by the VM; a debugger may mark the slot there */
    union { int64_t i; uint64_t u; double f; } v;   /* at offset 8, aligned */
} kqvm_slot_t;                 /* 16 bytes */
```

| What the slot holds | Tag | Value |
|---|---|---|
| nothing yet | `KQVM_SLOT_EMPTY` (0, which is also the tag of `int8`) | 0: an empty slot reads as the `int8` 0 |
| an integer | its type (`INT32`, `UINT64`, an enum…) | `v.i`, sign-extended, or `v.u` |
| a float | `FLOAT64` or `FLOAT32` | `v.f`, a `double` in both cases |
| a reference | its type (`STRING`, a class, an array…) | the object's address in `v.u` |
| an address, a function reference | `ADDRESS` | `v.u` |
| a variant | the type of the **arm** it holds, not that of the variant | the arm's value, as above |
| a struct or a tuple by value | its type | **tag slot**: the value is unused, the bytes follow (below) |

**A composite by value occupies 1 + ⌈width / 16⌉ slots.** The tag slot carries its type;
each payload slot that follows holds 16 raw bytes of the composite, laid out as in the
heap (the fields at their natural offset from the first payload slot: an 8-byte field is
aligned on 8). A 12-byte `Point` takes two slots.

```
  slot k        slot k+1                        slot k+2
 ┌──────────┐  ┌──────────────────────────────┐ ┌──────────────────────────────┐
 │ tag: Vec3│  │ x (f64)      │ y (f64)       │ │ z (f64)      │ (padding)     │
 └──────────┘  └──────────────────────────────┘ └──────────────────────────────┘
  tag slot      payload: the struct's bytes, as in the heap, with no tag of their own
```

A payload slot has **no tag of its own**: its first bytes are the composite's. Nothing
in the slot tells it apart from a tag slot. The collector knows it from the function's
**locals table**: every local or parameter of composite type is declared there with its
slot and its live range, and so is a composite temporary (the assembler declares it at
its first write). During the live range, the root walk hands the composite to the
collector by the address of its payload and skips its slots
([11](11-garbage-collector.md)). `KQVM_SLOT_CONTINUED` (`0xFF`, the same value as
`KQVM_TYPE_NONE`) is never written by the VM; the walk ignores a slot that carries it.

How a composite enters the slots and leaves them:

| Instruction | Effect |
|---|---|
| `move a, b` | if `R[B]` is a composite: `1 + ⌈width / 16⌉` slots copied (`memmove`); otherwise one slot |
| `ssetf a, F, c` | writes the field into the payload of `R[A]` and sets the tag of `R[A]` to the field's owner type: a local written field by field is a complete composite |
| `sgetf a, b, F` | reads a field of the payload of `R[B]` |
| `getf`, `geti`, `pop` of a composite field or element | `kqvm_vm_composite_to_slots`: tag, payload slots zeroed, bytes copied |
| `setf`, `seti`, `push`, `insert` of a composite | the payload bytes copied into place |
| `ret a` | `1 + ret_slots` slots ([6.4](06-calls.md#64-the-return)) |
| `lea a, b` | the address of the first payload slot (2.6) |
| a native, an actor message | the adapter copies tag and bytes onto the native stack; a message sends the address of the bytes to the transfer ([6.6](06-calls.md#66-natives-the-adapter), [15](15-actors.md)) |

A **variant** is a composite in memory (2.6) but not in a slot: the slot holds the
arm's value, tagged by the arm. A struct or a tuple held by a variant reaches the slot
**through a pointer** to its bytes (tag `pointer<T>`).

## 2.4 The stack region

`kqvm_vm_init_common` takes `[stack_base, stack_top)`, rounded to 16 bytes at both ends,
and divides it:

```
 stack_base (rounded)                                                     stack_top
 │ function windows: grow up from the bottom ──▶               … │ regs[0..15] │ reply   │
 │ vm->stack[0] = slot 0 of the entry function                   │ 16 slots    │ 4 slots │
 │                                                               ▲             ▲ 64 bytes
 │                                               vm->stack + stack_slots       stack_top - 64
 │                                    native stack during a call ◀── grows down from here
```

| Zone | Contents | Who writes it |
|---|---|---|
| `vm->stack[0 .. stack_slots)` | the function windows (slots) | the VM, at each call ([06](06-calls.md)) |
| `vm->regs[0]` | EXC, the current exception | `kqvm_vm_raise`, read by `exc` ([09](09-exceptions.md)) |
| `vm->regs[1 .. 15]` | the exceptions parked during a `finally` | `kqvm_vm_raise`, `finally_end` |
| the last 64 bytes | a native's reply slot | the adapter zeroes it, the native writes into it |
| below the reply slot | a native's arguments, on the native stack | the adapter ([6.6](06-calls.md#66-natives-the-adapter)) |

The collector walks the frame slots, the 16 `regs` slots and, during a native call, the
native stack `[native_sp, stack_top)`.

**Current limit.** The native stack has no room of its own: it grows down from
`stack_top - 64` **over** the `regs` slots, starting with `regs[15]`. Native arguments
thus overwrite the last parked exceptions, and EXC beyond about 256 bytes of arguments.

### The native stack is tagged

Natives and syscalls read their arguments on a stack whose every slot **describes
itself**: 4 bytes of tag (`KQVM_SLOT_TAG_BYTES`), the value, then padding up to a
multiple of 4 (`KQVM_SLOT_SIZE`). This is the runtime's convention (`kqvm_stack_push`,
`kqvm_stack_pop`, `memory.h`); `cpu->r[SP]` designates its bottom during the call.

```
 ┌────────┬────────────────────────┬──────┐
 │ tag u32│ value (little-endian)  │ 0…   │   size = (4 + width + 3) & ~3
 └────────┴────────────────────────┴──────┘
 ▲ slot address             ▲ address + 4: the value follows the tag
```

| Slot tag | Slot size |
|---|---|
| `NONE` | 4: the tag alone, no value |
| `int8`, `int16`, `uint8`, `uint16`, `bool`, `char` | 8 |
| `int32`, `uint32`, `float32`, `wchar` | 8 |
| `int64`, `uint64`, `float64`, `string`, `pool`, `address`, `actor_ref`, `future`, `INTERIOR`, `OBJREF` | 12 |
| user reference (class, array, `pointer<T>`…), enum | 12; an enum occupies only 4 bytes of value there |
| composite by value | `4 + kqvm_rtti_type_size` rounded to 4: its bytes are **in place** |

`kqvm_primitive_slot_size` (`types.h`) gives the size of a primitive slot. Since each
slot gives its size by its tag, the stack reads from `SP` up to `stack_top` without
guessing anything: `kqvm_gc_walk_tagged_region` (`trace.c`) walks it this way.

A slot of size 0 would not advance `SP`: its tag would overwrite that of the slot above.
That is why `NONE` takes 4 bytes.

## 2.5 The heap object header

Every heap block starts with a 16-byte header (`kqvm_obj_header_t`) and ends with a
4-byte **footer**, a copy of `block_size`.

```
 0          4             8              12    13    14            16                     block_size - 4
 ┌──────────┬─────────────┬──────────────┬─────┬─────┬─────────────┬──────────────────────┬────────┐
 │ type_id  │ block_size  │ payload_size │ gen │mark │ gc_survived │ payload…      slack  │ footer │
 └──────────┴─────────────┴──────────────┴─────┴─────┴─────────────┴──────────────────────┴────────┘
 ▲ header                                                          ▲ object address       ▲ equals block_size
   (header_offset)                                                   (header_offset + 16)
```

| Field | Role |
|---|---|
| `type_id` (u32) | dynamic type of the object; `KQVM_HEAP_FREE_TYPE_ID` (`0xFFFFFFFF`) for a free block |
| `block_size` (u32) | total size of the block: header, capacity, footer; a multiple of 16, at least 32 |
| `payload_size` (u32) | requested size, the one the object uses (string length, size of a struct…) |
| `generation` (u8), `mark` (u8), `gc_survived` (u16) | GC state ([11](11-garbage-collector.md)) |

**Why a header in the heap.** An object's type is read in O(1) from its address. The
allocator, the tracer and compaction walk the heap block by block (`+= block_size`) with
this information alone.

Two functions read an object's type from its address. Which one to call depends on what
the caller **knows** about the address:

| Function | For whom | What it checks |
|---|---|---|
| `kqvm_heap_object_type_at` | a **typed reference**: slot tagged with a class, an array, a string; reference-typed field; `OBJREF` | bounds, alignment on 16, block not free. The address is an object start by construction |
| `kqvm_heap_resolve_object_type` | a **word nobody vouches for**: debugger, reflection on a bare `address` | everything below |

`kqvm_heap_resolve_object_type(mem, addr, &type)` answers "is `addr` **exactly** the
start of a live object?". It checks:

1. `addr - 16` is in `[heap_base, heap_base + heap_used)` and aligned on 16 from
   `heap_base` (checked **before** reading the header: reading a misaligned header is
   undefined behaviour);
2. that a block starts there: by a walk of the blocks from `heap_base`
   (`kqvm_heap_find_object_type_slow`, linear) in the shipped VM, by the object-start
   table in a checking build (`KQVM_HEAP_VALIDATE`);
3. as a guard against a corrupt heap: the block is not free, `block_size` is plausible,
   the footer at `header + block_size - 4` equals `block_size`.

**A reference that does not designate the start of an object.** A **view** (a reference
to a parent placed after the first one, multiple inheritance) points to a hidden word
inside the object. `kqvm_heap_object_start(mem, addr, &start)` finds the start of the
block that contains an address; the VM uses it for the dynamic type of a reference
(`kqvm_vm_dynamic_type`), for the equality of two references and for the deep copy
([08](08-classes.md)). An `INTERIOR` address is never offered to these functions as a
root: the slot that holds the array holds the object.

## 2.6 Reading and writing typed memory

A memory read or write needs a **storage type**: how many bytes, and how to extend them.
It never comes from the object read: it comes from a table.

| Instruction | Address | Storage type |
|---|---|---|
| `getf`, `setf` | `R[B]` (or `R[A]`) + field offset | the field's entry in the module's field table ([04.7](04-loading.md#47-the-field-table)) |
| `sgetf`, `ssetf` | address of the slot's payload + offset | same |
| `geti`, `seti`, `pop`, `push`… | array element | the element type of the array header (`kqvm_array_load`) |
| `loadg`, `storeg` | the global's address | the module's global table |
| `cast` of a `pointer<T>` to a value | the address the slot holds | `T` |

`kqvm_vm_load_typed(vm, slot, addr, type)` and `kqvm_vm_store_typed(vm, addr, type, slot)`
perform the scalar accesses. Their rules:

- **An enum** is stored on 4 bytes (`INT32`); read, the slot keeps the enum's tag.
- **A typedef** takes the width of its base type (`kqvm_rtti_true_type_id`).
- **A float** is rewritten at the field's width, whatever the slot's width: a `float64`
  written into a `float32` field is converted.
- **A global typed by a pool constant** reads as `STRING` (the loader retags it when it
  reads the global table).
- **A variant in memory** is `[arm tag (u32)][arm value]`, tag 0 being `nil`. The read
  returns the arm's value, tagged by the arm; a struct or tuple arm is returned through a
  pointer to its bytes in place (no allocation during a read). The write looks for the
  arm whose type is the slot's tag (`kqvm_vm_variant_arm_of`) and writes its tag then its
  value; an empty slot, a null address or a null constant write `nil`.
- **A composite by value** is not a scalar: both functions refuse it, and the
  instructions copy its bytes between memory and slots (2.3).

Each read calls `KQVM_MEM_ACCESS_HOOK`, empty in `kqvm`: that is where `kqvm-dbg` stops on
a data breakpoint ([18](18-debugger.md)).

**Addresses.**

| Instruction | Returns | Tag |
|---|---|---|
| `lea a, b` | a composite: the address of its first payload slot; a scalar or a reference: the address of its value (`slot + 8`). An empty slot is judged from the locals table (a composite not yet written, or an `int8` local) | `ADDRESS` |
| `leag a, g` | the address of the module's global `g` | `ADDRESS` |
| `itemaddr a, b, c` | the address of element `R[C]` of array `R[B]` | `INTERIOR` |
| `memcpy a, b, c` | copies `R[C]` bytes from address `R[B]` to address `R[A]` (`memmove`, through `kqvm_mem_ptr`) | — |

A slot address stays valid as long as the frame lives; a global's address, for the whole
program. Both are `ADDRESS`, which the collector does not trace.

## 2.7 Globals shared between actors

Each actor has its own `kqvm_mem_t`: private heap and stack region, collected
independently. The globals, however, are **a single mutable region**: a write by one
actor is seen by the others. The code of an actor class does not access them directly
(`kqc` refuses it, [15](15-actors.md)): an actor reaches them through the ordinary
functions it calls. `kqvm_run` (`main.c`) builds a `kqvm_globals_t` view on the bytes
`[0, heap_base)` of the root arena, without a copy:

```c
typedef struct kqvm_globals {
    uint8_t* buf;                        /* = the root's arena */
    size_t data_base, data_size, pool_base, pool_size, bss_base, bss_size;
    size_t total_size;                   /* = the root's heap_base, DYNLIB included */
    pal_mutex_t* mutex;                  /* single lock of the whole region */
    struct kqvm_cpu* root_cpu;            /* the root CPU, source of the copies */
} kqvm_globals_t;
```

An actor is created by `kqvm_mem_init_shared(mem, globals, heap, stack)` (`actor.c`),
which places its heap at `heap_base = globals->total_size`. The bytes `[0, heap_base)`
of its own buffer stay unused.

```
root arena       ├ DATA │ POOL │ BSS │ DYNLIB  ┤ root HEAP   │ root STACK   │
                 ▲ kqvm_globals_t.buf           ▲ total_size
actor A arena    ├ (unused, never read) ───────┤ HEAP of A   │ STACK of A   │
actor B arena    ├ (unused, never read) ───────┤ HEAP of B   │ STACK of B   │
```

**The invariant that makes everything else simple: an address `< heap_base` is always a
global, in any actor.** Its value alone tells which buffer to read it in.
`kqvm_mem_ptr(mem, addr)` returns `globals->buf + addr` if `mem->globals` is set and
`addr < total_size`, otherwise `mem->buf + addr`.

| Access | How |
|---|---|
| Anything that can designate a global: `loadg`, `storeg`, `getf`/`setf` through an address, `memcpy`, a pool string | `kqvm_mem_ptr` |
| Object headers, contents of a heap object, allocator | `mem->buf + addr` directly: the address is in the heap by construction |

**The root goes through the same view.** Its globals are in its own buffer, but
`kqvm_run` also sets `program.mem.globals = &root_globals`, a view on that same buffer:
no address changes.

**The lock.** `kqvm_mem_global_lock` / `_unlock` take the region's mutex when the address
is a global and the mutex exists. It is **coarse** (one mutex for the whole region) and
**non-recursive**. The runtime takes it around the accesses that read or write several
bytes of a global at once: `kqvm_actor_import_global` (below), the copy of a global
composite onto the native stack, serialisation, FFI, compaction of the root. `loadg` and
`storeg` take it around the read or write of a global that holds a reference or a
composite (`cpu.c`, `L_LOADG` and `L_STOREG`). **A scalar global** (a number, a `bool`, a
`char`, an enum, on an aligned word of 8 bytes at most: `kqvm_vm_global_scalar_width`) is
read and written **without the lock**, by an atomic access (acquire on read, release on
write): twelve actors that read a module constant do not wait for each other. `memcpy`,
`getf` and `setf` through an address do not take it.

**The mutex is created at the first `spawn`.** `root_globals.mutex` is `NULL` at startup;
`kqvm_vm_actor_spawn` creates it at the first `actor_spawn`. Before that, the root is
alone. The first `spawn` always runs on the root, and the actor starts only once posted
through its scheduler's mutex, which publishes the pointer to the thread that will run
it.

> **What the lock does not guarantee.** `x = x + 1` on a global is a read then a
> separate write: two actors, or an actor and the root, can lose an update.

### A root heap object, read by an actor

A global that holds a heap object (a string built at run time, an array, a `map`) holds
an offset into the **root's** heap. All heaps start at the same `heap_base`: read in the
actor's heap, that offset would designate what the actor allocated there. The language
lets an actor read a `val` of plain data, and the value is immutable: what it reads is
therefore a **copy**.

`kqvm_actor_import_global` (`runtime.c`) makes this copy:

| point | rule |
|---|---|
| when | `loadg` in a CPU that is not the root (`globals->root_cpu != cpu`), of a global of string or reference type (`kqvm_rtti_is_reference_field`), whose value is `>= total_size` |
| what | a deep copy (`kqvm_deep_copy_value_ex`) from the root CPU to the actor's |
| lock | the value is read again and the object copied **under the globals lock**; compaction of the root, which moves the object and rewrites the global, takes it too |
| collection | suspended in the actor during the copy; heap exhausted: full collection and a new copy, then compaction and replay of `loadg` ([5.7](05-execution.md#57-safe-points)) |
| no copy | a pool string or another global (offset `< total_size`), the null reference |
| cost | **every read copies** the whole object, with no cache: a `var` read the same way sees the value of the moment |

Collection of the root moves nothing and does not need the lock: an object held by a
global stays alive, and the copy takes only the payload, never the header where the root
writes its marks. **Out of scope**: an actor writing into a global (the language forbids
it in the actor's code), and a change by the root of the contents of a `val` while an
actor copies it.

**Why a fixed region rather than a grown shared buffer.** The sizes of DATA, POOL, BSS
and DYNLIB are fixed at load time. A buffer that would be reallocated would invalidate
the pointers other threads already hold.

## 2.8 `clone`: the deep copy

`clone a, b` (`CLONE`, `0xAA`) copies **the whole graph reachable** from `R[B]` into
`R[A]`, with `kqvm_deep_copy_value_ex` (`deepcopy.c`). The same walk serves to copy a
value to another actor's heap ([15](15-actors.md)); only the destination CPU changes.

- **A reference**: `kqvm_vm_deep_copy` suspends collections (`cpu->gc_suspended`) and
  copies.
- **A struct or a tuple in slots**: its bytes are first copied into a heap block, deep
  copied from there (an object it references is copied, a pointer shared), then the copy
  comes back into the slots of `R[A]`.

```mermaid
flowchart LR
    V["source value"] --> K{"kind?"}
    K -->|"primitive, ACTOR_REF, null,<br/>address outside the heap -- pool, global"| P["returned as is"]
    K -->|"composite by value<br/>-- the value is its address"| C["copy of its RTTI size<br/>into the destination heap"]
    K -->|"heap object, or view of an object"| E{"already copied?<br/>seen table"}
    E -->|yes| S["same copy:<br/>sharing and cycles preserved"]
    E -->|no| A{"actor instance?"}
    A -->|yes| P
    A -->|no| Q["raw copy of the block,<br/>queued"]
    Q --> D["draining the queue:<br/>rewrite each reference<br/>of the copy"]
```

| Point | Rule |
|---|---|
| Walk | a **queue**, no C recursion: a chain of any length costs heap, never C stack |
| Sharing and cycles | the `seen` table (source → copy) guarantees that two references to one object stay two references to a single copy |
| View | the whole object is copied; the reference returned is the view at the same offset in the copy |
| Actor | an instance of an actor class (`kqvm_rtti_is_actor_class`) is never duplicated: it is an identity |
| INDIRECT array | element storage contiguous with the block is rebased onto the copy; a separate buffer is copied |
| Native `map` | its `ptr` fields (buckets, `next`, value) are rewritten explicitly (`map_layout.h`), the value according to `val_kind` |
| First word of a class | copied to **another** heap, it is reset to 0; the owning VM rebuilds it from the object's header at the first `callm` (`kqvm_vm_object_vtable_word`) |

During the copy, **collections are suspended**: the copies already made are held only by
the walk's C tables. If an allocation fails, the copy is **abandoned entirely** and the
heap reported exhausted; `clone` runs a full collection and starts again once, then
compacts and replays itself ([5.7](05-execution.md#57-safe-points)). A truncated copy would be
wrong without saying so.

An array copy that takes only the arrays (the value semantics of arrays, `aown`) goes
through `kqvm_copy_arrays_in_value` and `kqvm_copy_arrays_in_elements`, in the same file
([07](07-strings-and-arrays.md)).

## 2.9 Invariants to preserve

- **No C pointer in the arena.** A Koloq address is an offset; a slot has an address
  like any other memory.
- **Nothing is stored at address 0.** It is the null reference; the linker keeps 16
  bytes of zeros there. A new region placed at the head of the arena must preserve this
  guard.
- **Every read of an object you did not allocate goes through `kqvm_obj_at`** (an
  element, a field, a `map`): it may be frozen, below `heap_base`, in the globals buffer
  (2.11). A direct read `mem->buf + addr` would fault there in an actor, whose arena does
  not reserve that range.
- **Every address that can designate a global goes through `kqvm_mem_ptr`.**
  `mem->buf + addr` is allowed only for an address known to be in the heap or the stack
  region of the current actor.
- **The globals lock is released on every exit path**, fault included, and is never
  taken on two addresses at once.
- **The globals stay below `heap_base`**, and `heap_base` has the same value in all
  actors. Adding a shared region means inserting it before the heap, like DYNLIB.
- **Never write into an uncommitted page.** Whoever lays out an arena by hand commits
  what they write (`kqvm_mem_commit_fixed`).
- **No real type has `KQVM_HEAP_FREE_TYPE_ID` as its identifier.** The allocator deduces
  from it that a block is free and may merge it.
- **Every block has its footer**, equal to `block_size`, after every allocation, free or
  growth: backward merging depends on it.
- **Every slot that holds a composite by value is declared** in the locals table, with
  its live range: a payload slot has no tag, and the collector would read its bytes as a
  tag and a value.
- **A composite by value is copied with all its slots** (`move`, `ret`, the native
  adapter): copying the tag slot alone would share another local's payload.
- **A memory read or write takes its type from a table** (fields, globals, array header,
  pointed-to type), never from the bytes read.
- **Every slot of the native stack has a tag whose size is known and non-zero**, `NONE`
  included. A new primitive tag is added to the tables of `kqvm_primitive_size` **and**
  of `kqvm_primitive_slot_size`, and to `kqvm_val_decode`.
- **A typed reference is an object start, or a view.** An interior address carries
  `INTERIOR`; an in-place composite is never offered to the header test.
- **An object held by C code across a collection is held under a traced tag**: its
  type, or `OBJREF`. `ADDRESS` is opaque as a root: an object held under that tag alone
  is collected.
- **Everything that copies an object graph goes through `deepcopy.c`** and suspends
  collections during the copy.

## 2.10 Testing

| Test | What it covers |
|---|---|
| `tests/test_value.c` | value codec and native stack slot codec, slot sizes, 4-byte `NONE` slot |
| `tests/test_mem_shared.c` | `kqvm_mem_init_shared`, redirection of globals |
| `tests/test_vm_objects.c` | composites by value in slots, fields, globals, `clone`, `memcpy` |
| `tests/test_vm_gc.c` | composites in slots under collection and compaction |

## 2.11 The frozen region

The values that a `gc_freeze` native (`0x0D09`) copies **once**, and that all the actors
of the process then read **in place**, without a copy.

| | |
|---|---|
| **Code** | `include/kqvm/frozen.h`, `src/core/frozen.c` (the region, its blocks), `src/core/rt_frozen.c` (`kqvm_frozen_value`), `src/native/gc_natives.c` (`gc_freeze`), `src/core/deepcopy.c` (`KQVM_COPY_FREEZE`), `src/pal/pal_*.c` (`pal_mem_protect`, `pal_mem_guard_region`) |

**Where.** In the root's buffer, after the `.kqd` region, on a boundary of
`KQVM_FROZEN_ALIGN` (64 KiB, the largest page of the hosts) and with a size that is a
multiple of it: the heap that follows starts at the same address on all hosts, whatever
their page size. Below `heap_base`, so in `[0, total_size)`: an address of the region is
shared like a global. `kqvm --frozen-size` sets its size (64 MiB by default, `0`: none).
It is **reserved**, never committed in advance: 64 MiB of address space, and no page as
long as nothing is frozen.

**The blocks.** A `freeze` writes a block: whole pages, committed when it is opened
(`kqvm_frozen_block_open`), then **sealed read-only** (`kqvm_frozen_block_seal`,
`mprotect` or `VirtualProtect`). The region holds the table of its blocks, under its own
mutex; a block that does not fit is refused. Nothing is freed.

**Freezing: two copies.** `kqvm_frozen_value` first copies the value into a work heap, in
`KQVM_COPY_FREEZE` mode: what a `clone` refuses (an exclusive class, a `future`), and in
addition an actor, an actor reference, a function value; nothing is then written into
the region. A `transient` field **keeps what it holds** (both copies are in
`KQVM_COPY_FREEZE`, whereas an ordinary copy zeroes it): `freeze e` receives `clone e`
(the compiler compiles it that way), whose initialisers have just run, which gives the
language rule ("evaluated by its initialiser at the time of freezing"), and what it
holds goes through the same refusals as the rest. With the exact size known, it opens a
block and copies the work heap again into a **view of the block as a heap** (the same
allocator, the same order: it fits); the objects take their final addresses there, then
the block is sealed. A pool string and an already frozen value are returned as they are;
a constant array of the data is copied (a global can be written). A refusal, or a full
region, raises `FrozenException`.

**Reading.** A frozen object is read like any other, through `kqvm_obj_at`:
`shared_below` is an actor's `heap_base`, and an address below it is read in
`globals->buf`; the root, whose buffer holds that range, does not pay the test.
`kqvm_heap_object_type_at` reads its header in the region (a type test, method dispatch,
`map_is_map`). The vtable word of a shared object is **never rewritten** there (each VM
numbers its tables): it is recomputed at each call. The globals lock is not taken for an
address of the region, which never changes. The copy of a message lets an address
outside the heap through: an actor receives a frozen value without a copy.

**The collector** does not see it: its marking and its compaction touch only the heap,
and a frozen value holds no reference to a private heap.

**A write** into a sealed block faults; `pal_mem_guard_region` (installed by `main.c`)
names it: `kqvm: a write into the frozen region: a frozen value is read-only (at offset …)`,
the program's output flushed first, exit code 70. On POSIX, `sigaction` on `SIGSEGV` and
`SIGBUS`, chained to the previous handler (ASan's); on Windows, a vectored handler.

**An actor's arena** reserves only its heap and its stack (`unreserved_below`): without
this, each actor would have reserved 64 MiB of addresses for a region it reads only in
the root's buffer. A direct access `mem->buf + addr` below `heap_base` faults there
instead of reading zeros.

*Tested by* `vm/tests/test_frozen.c` (the blocks), `vmlang/389_frozen_values`,
`vm/frozen_write`, `vm/frozen_region_full`.
