# 12. Garbage collector: compaction

> **In short.** Collection frees blocks but leaves them where they are: the heap
> fragments, and a large allocation can fail while enough free bytes remain in total.
> Compaction slides the live objects towards the bottom of the heap and **rewrites** every
> reference to them: heap fields, frame and stack slots, native registers, globals,
> addresses kept in C by the CPU. Each reference is read with its type, as for collection.
> An object stays in place (it is **pinned**) only if a value that designates it cannot be
> rewritten: a value of an unknown type, a debugger watch, or what a running native may
> hold in C variables.

| | |
|---|---|
| **Code** | `include/kqvm/compact.h`, `src/gc/compact.c`; stack walk `kqvm_gc_walk_stack` in `src/gc/trace.c` and `kqvm_vm_stack_walk` in `src/core/cpu.c`; triggering in `src/core/cpu.c` (`COMPACT_RETRY_OR_FAULT`, `COMPACT_IF_DUE`) and `src/core/runtime.c` (`kqvm_cpu_heap_alloc`) |
| **Prerequisites** | [11 Collection](11-garbage-collector.md), [10 Allocator](10-allocator.md) |

---

## 12.1 The principle in one picture

```
before      ┌────┬──────┬────┬──────┬────┬──────┬────┬─────────────────────
            │ A  │ free │ B* │ free │ C  │ free │ D  │ never allocated (zeros)
            └────┴──────┴────┴──────┴────┴──────┴────┴─────────────────────
                          ▲ B is pinned: a value that designates it cannot be rewritten

after       ┌────┬──────┬────┬────┬────┬─────────────────────────────────────
            │ A  │ free │ B* │ C' │ D' │ never allocated (zeros)
            └────┴──────┴────┴────┴────┴─────────────────────────────────────
                          B stays in place; C and D slide behind it,
                          and every reference to C or D is rewritten
```

A does not move (nothing precedes it). The gap before B, pinned, stays a free block. C
and D slide down, then the freed end of the heap is zeroed. With no pinned block, the
normal case, the whole live heap ends up packed at the bottom.

## 12.2 Sequence: `kqvm_gc_compact`

```mermaid
flowchart TB
    Z{"safe point?<br/>(no nested call,<br/>collections not suspended)"} -->|no| R(["refused: nothing moves"])
    Z -->|yes| A["1. Full collection<br/>after it, every allocated block is live"]
    A --> B["2. PLAN<br/>list the blocks, pin (roots then heap),<br/>compute the new addresses"]
    B --> C["3. PATCH<br/>rewrite each reference of the heap, then of the roots,<br/>objects still in place"]
    C --> D["4. MOVE<br/>slide the blocks, rebuild the free lists,<br/>zero the end"]
```

| Phase | Functions, in order | Writes to the heap? |
|---|---|---|
| PLAN | `kqvm_compact_plan_collect`, `kqvm_compact_pin_roots`, `kqvm_compact_pin_heap`, `kqvm_compact_plan_layout` | no |
| PATCH | `kqvm_compact_patch`, `kqvm_compact_patch_roots` | references only |
| MOVE | `kqvm_compact_move` | yes |

**Why rewrite before moving?** As long as nothing has moved, each old address designates
a single object. Once the blocks are moved, the new address of an object may be the old
address of another: a slot already fixed could not be told apart from a slot still to
fix.

## 12.3 Pinning

A block is pinned when a value that designates it cannot be rewritten. Roots are not in
this case: each one carries its type. The two root passes (`kqvm_compact_pin_roots`,
`kqvm_compact_patch_roots`) share a single visitor, `kqvm_compact_visit_roots`, which
handles a root as PATCH handles a heap slot.

| Root | How it is read | Handling |
|---|---|---|
| Registers of `kqvm_cpu_t` (except FP and SP), those of the native convention | by their tag (`kqvm_root_value_in_c`); `r_base[]` by address (`kqvm_root_c_address`: no code fills it, its entries are 0) | rewritten |
| Stack | by the VM's walk (`kqvm_gc_walk_stack`, which calls `kqvm_vm_stack_walk`, [11.4](11-garbage-collector.md#the-stack-the-vm-frames)): frame slots by their tag, declared composites walked in place, `vm->regs` (EXC, parked exceptions), tagged region of a native | rewritten |
| Globals | by the RTTI globals table (program and loaded libraries), **by the root only** | rewritten |
| Addresses kept in C by the CPU | runtime vtable cache and index, `last_uncaught_exc_addr`, native root stack (`native_roots[]`), actor instance, reply of a blocking native (`pending_wait_native_value`) | rewritten |
| Registers and stack of a compaction **entered from inside a native** (`alloc_may_compact`) | by value, without looking at the type | **pinned** (`pins_live_frame`) |
| Debugger watches | the address is held by the client (`dataId`) | **pinned** (`pins_debugger`) |
| Root value of a type unknown to the table | — | **pinned** (`pins_roots_unknown`) |
| Tagged region the walk does not read | fallback: each 8-byte word, every 2 bytes, from `SP` to `stack_top` | **pinned** (`pins_stack_fallback`) |
| Ambiguous heap slots, undescribed blocks | see 12.4 | **pinned** |

### Classifying a root value

`kqvm_root_classify` sorts each value by its type:

| Type of the value | Class | Effect |
|---|---|---|
| `string`, `address`, `INTERIOR`, `OBJREF` | precise | rewritten |
| array, pointer, function value, class (except actor), typedef to one of them | precise | rewritten |
| struct, tuple, variant in memory (stack, global) | — | walked in place (`kqvm_walk_inline`), each field classified in turn |
| other primitive, enum, future, actor class | none | left as is |
| type the table does not know | ambiguous | its target is pinned |

A precise value is translated by `kqvm_compact_translate`: an address that falls in a
moved block follows that block, **object start or interior address**; any other address
is returned unchanged. This is what makes `address` precise here, while it is opaque for
collection:

| What an `address` holds | Outcome |
|---|---|
| a heap address, interior or not | follows its block |
| a stack address (`lea`) or a global address (`leag`) | outside any block: unchanged |
| a function reference (`loadfn`) | carries `KQVM_FNREF_BIT` (bit 60, [6.9](06-calls.md#69-function-references-and-modules)), far beyond the heap: unchanged |
| a host pointer (FFI) | far beyond the heap: unchanged |

A **function value** produced by the compiler is the tuple `__nx_funcobj`
`{env : address, code : int64}`, stored by value in slots: it is walked in place. `env` is
a precise address, rewritten if it falls in a moved block; the `code` word holds the
function reference as an `int64`, never followed. The compiler's other records (closure
environment, iterator state) are ordinary tuples. A future is a correlation identifier,
an actor reference an identifier: there is nothing to rewrite. An integer that equals an
address is an integer: neither pinned nor rewritten.

### Compaction entered from inside a native

A last-resort compaction ([12.6](#126-when-compaction-runs)) starts from an allocation, in the middle of a
native. The C code of that native copied its arguments into local variables before
allocating, and compaction cannot rewrite a C variable. When `cpu->alloc_may_compact` is
set, the pinning pass therefore pins, **by value and without looking at the type**:

- each register `r[i]` and each `r_base[i]` (except FP and SP);
- each value that the stack walk hands over below a bound: `FP + 24`, brought back to
  `stack_top` when it exceeds it or when `FP` is 0. `FP` is always `stack_top`
  (`kqvm_cpu_init`): the **whole** stack is pinned, slots of every frame, `vm->regs` and
  the native's tagged region. A value of at least 8 bytes is pinned by each of its 8-byte
  words, taken every 4 bytes in a composite (`kqvm_root_pin_live`).

Globals and addresses kept in C are rewritten normally. PATCH then goes over these same
values without changing anything: a pinned block translates to itself.

The sites that set `alloc_may_compact` are written against this contract: after the
allocation they re-read what is *behind* their arguments (the buckets of a `map`), never
the arguments themselves. A requested compaction (`lang.gc.compact()`, syscall), the one a
VM instruction starts before replaying, and the one at the safe point of the stress
binary pin none of this: they rewrite the slots.

### Globals belong to the root's heap

All actor heaps start at the same `heap_base`: an offset stored in a global makes sense
only in the root's heap. An actor that reads such an object receives a copy of it in its
own heap ([2.6](02-memory.md#26-reading-and-writing-typed-memory)), and the language forbids it to write a global. An
actor's compaction therefore does not rewrite the globals and pins nothing through them
(`kqvm_root_globals` stops if `mem->globals->buf` is not this heap's buffer); the root's
compaction rewrites them by their type, **under the globals lock**: an actor may be
copying the object it moves.

### Counting the pins

The plan counts its pins by source: `pins_roots_unknown`, `pins_stack_fallback`,
`pins_debugger`, `pins_live_frame`, `pins_heap_ambiguous`, `pins_untyped_block`. A block
counts once, under the first source that pins it. `KQVM_COMPACT_REPORT=<file>` writes one
line per compaction ([12.9](#129-testing-and-measuring)). On a sound program, outside last-resort compaction
and outside the debugger, all these counters are 0.

## 12.4 Heap slots: precise or ambiguous

PATCH and the pinning pass share the same heap walk (`kqvm_walk_block`, once per block of
the plan). It follows the tracer's layout rules
([11.4](11-garbage-collector.md#walking-an-object)) and classifies each slot
(`kqvm_walk_classify`):

| Class | Slots | Handling |
|---|---|---|
| **Precise**: always holds an address, or 0 | `string`, `address`; array, pointer, function type, class (except actor), `__koloq_map_ptr`, typedef to one of them; word 0 of an instance (the VM's vtable word, `KQVM_VTABLE_WORD`, a small integer outside the heap, translates to itself; a runtime vtable follows its block); element pointer of an INDIRECT array; `reflect.Any._addr`; links of a `map` (buckets, key, `next`); value of a `map` entry whose `val_kind` is a reference or a composite | **rewritten** by PATCH |
| **Ambiguous** | a type the table does not know | its target is **pinned** (`pins_heap_ambiguous`) |
| **None** | primitive, enum, future, typed field of an actor class (an identifier); struct, tuple, variant (walked in place) | ignored |

Some blocks are not walked by their RTTI:

| Block | Handling |
|---|---|
| String (`KQVM_TYPE_STR_VALUE`) | bytes: nothing |
| `map` header | its bucket pointer, precise |
| `map` entry | key and `next` precise; value according to `val_kind` |
| Element buffer of an INDIRECT array | flagged `is_buffer` (`kqvm_compact_flag_buffers`): its header carries the element type, not a description of the block; it is walked only through its array |
| Runtime vtable (block of type `address`, `kqvm_cpu_get_or_build_vtable`) | code addresses: nothing to rewrite, nothing to pin |
| Any other block the tracer does not describe (boxed primitive, future, unknown type) | its words cannot be rewritten: every block designated by an 8-byte word read at **every** byte offset is **pinned** (`pins_untyped_block`) |

Two cases need attention:

- **The value of a `map` entry** may be a number that happens to equal the address of a
  moved block. Only `val_kind` says whether it is a reference: a naive rewrite would
  corrupt the integer.
- **The element pointer of an array** designates either the inside of the array's block
  (inline elements) or the separate buffer. `kqvm_compact_translate` handles both: an
  interior address follows its block.

Pinned blocks are walked by PATCH too: they do not move, but their fields may point to
blocks that move.

## 12.5 PLAN and MOVE in detail

**PLAN** writes nothing to the heap. The plan is an array of entries sorted by address,
one per allocated block:

```
 kqvm_compact_entry_t
 ┌────────────┬────────────┬────────────┬────────┬───────────┐
 │ old_header │ new_header │ block_size │ pinned │ is_buffer │
 └────────────┴────────────┴────────────┴────────┴───────────┘
```

1. `kqvm_compact_plan_collect` lists the non-free blocks, in address order.
2. `kqvm_compact_pin_roots` then `kqvm_compact_pin_heap` pin (12.3, 12.4).
   `kqvm_compact_pin_address` pins the block that **contains** an address, header, payload
   or slack (`kqvm_compact_plan_find`, binary search).
3. `kqvm_compact_plan_layout` assigns the new addresses: a cursor starts at `heap_base`;
   each movable block is placed at the cursor, a pinned block stays in place and the
   cursor jumps behind it. A block slides whole, slack included: its size does not change.

`kqvm_compact_translate(plan, addr)` then gives the future address of any address:

```
 entry: old_header = 0x5040, new_header = 0x5010, block_size = 48

 translate(0x5050)  →  0x5020      start of the payload
 translate(0x5058)  →  0x5028      interior address: same shift (-0x30)
 translate(0x9000)  →  0x9000      outside any block of the plan: unchanged
```

**Why the gap before a pinned block is always valid.** What separates the cursor from a
pinned block is made only of freed or already slid blocks, each of at least
`KQVM_HEAP_MIN_BLOCK_SIZE` (32) bytes. The gap is therefore 0 or at least 32 bytes, and
always forms a correct free block.

**PATCH** goes over the heap (`kqvm_compact_patch`: each block of the plan except the
buffers), then over the roots (`kqvm_compact_patch_roots`). Each precise slot receives
`kqvm_compact_translate` of its value; `plan->rewritten` counts the modified slots.

**MOVE** (`kqvm_compact_move`):

1. Empties the free lists (`kqvm_heap_free_lists_init`) and, in a `KQVM_HEAP_VALIDATE`
   build, the object-start table (`kqvm_heap_starts_reset`).
2. Walks the plan in increasing order of old addresses. Before a pinned block, the gap
   becomes a free block (`kqvm_heap_add_free_block`); nothing to merge, each gap is
   bordered by live blocks. A movable block slides by `memmove`, header, payload, slack
   and footer. A destination is never above its source: no write overwrites a block still
   to be moved.
3. **Zeroes the freed end**, then lowers `heap_used`. Every allocation beyond `heap_used`
   relies on intact zeros ([10.5](10-allocator.md#105-allocation-kqvm_heap_alloc)).
4. Increments `compaction_count`, which is part of the CPU's GC epoch
   (`kqvm_cpu_gc_epoch`): caches indexed by string address are thus invalidated.

## 12.6 When compaction runs

Compaction rewrites addresses: it can run only when no C code keeps a heap offset in a
local variable, or when what it keeps is pinned. Four paths trigger it.

```mermaid
flowchart LR
    E["lang.gc.compact()<br/>syscall 0x10, argument 10"] --> GC[kqvm_gc_compact]
    O["Allocation that fails<br/>in an audited native<br/>(alloc_may_compact)"] --> GC
    N["VM instruction<br/>whose allocation fails"] -->|"COMPACT_RETRY_OR_FAULT"| GC
    GC -->|"compaction succeeded"| RE["the instruction is replayed<br/>from its first word"]
    S["bin/kqvm_compactstress:<br/>compaction due"] -->|"COMPACT_IF_DUE,<br/>between two instructions"| GC
```

**1. Explicitly.** `lang.gc.compact()` returns the number of bytes moved; syscall `0x10`
(argument 10) returns the number of objects moved. A refused call returns 0.

**2. As the last resort of an allocation, in an audited native.** `kqvm_cpu_heap_alloc`
compacts before declaring the heap exhausted
([11.6](11-garbage-collector.md#116-when-collection-runs-kqvm_cpu_heap_alloc)), but only if the caller has set
`cpu->alloc_may_compact`. This counter is set only around audited code: what it keeps
from one allocation to the next is on the stack or in a register (so pinned, 12.3), or
re-read after the allocation.

| Audited sites | What makes them safe |
|---|---|
| natives `root_map_put`, `root_map_create` (`map_compacting`, `map_natives.c`) | arguments in the tagged region; the header created is stored in the reply slot before the second allocation; the buckets are re-read after each allocation |
| `kqvm_native_new_byte_array` (`runtime.c`), which creates the byte array a native returns | a single allocation |

Everywhere else, an allocation that fails in a native returns 0 and signals exhaustion
without compacting.

**3. By replaying the instruction.** A VM instruction whose allocation fails has not
written anything yet: it compacts and replays itself (`COMPACT_RETRY_OR_FAULT(words)`,
`cpu.c`). The macro synchronises the frame (`SYNC()`), clears `heap_exhausted` and
`has_pending_yield`, calls `kqvm_gc_compact`, reloads `base` and `fn` (compaction rewrote
the slots, not their position), then sets `pc` back to the first word of the instruction
(two words for an instruction with an `iAx` extension word). The slots the instruction
reads are re-read on the new pass: no C variable keeps an address, and this compaction
pins nothing.

| Instructions | What failed |
|---|---|
| `newobj`, `newstr`, `newarr` | the allocation of the object |
| `push`, `insert` | the growth of the element buffer (`kqvm_array_grow`) |
| `aclone`, `getrange` | the copy of the array |
| `str_cat`, `str_slice` | the result string |
| `clone`, `aown` | the deep copy, done with collections suspended: after a failure, a full collection (`kqvm_vm_collect`) and a second copy; if it fails again, compaction and replay |
| `loadg` in an actor | the copy of a global's object (`kqvm_actor_import_global`), after a collection and a second attempt |
| `calln` of a **pure** native | the native failed or signalled exhaustion: full collection and second call, then compaction and replay |

A native is **pure** (`kqvm_native_is_pure`) when it can run twice with no visible effect:
its only effect is its reply slot, and its arguments are still in the caller's slots (map
reads, `convert`, `text`, one-call `hash`, `regex`, in-memory `compress`, `serialize`,
`rtti`, `unicode`). A `calln` of a native that is not pure and that fails faults.

`vm->compact_retry_pc` and `compact_retry_count` limit replays to two compactions in a
row at the same word: a third failure is real exhaustion, and the instruction faults
without compacting (`kqvm: out of heap …`, [11.6](11-garbage-collector.md#116-when-collection-runs-kqvm_cpu_heap_alloc)). An
instruction that succeeds resets `compact_retry_pc` to `NULL` (`RETRY_OK()`): its next
failure is a new failure, not a failure "in a row". The macro also refuses, with an
immediate fault, under a nested call or with collections suspended.

**4. At the safe point of the stress binary.** In `bin/kqvm_compactstress`
(`-DKQVM_GC_COMPACT_STRESS=128`), `kqvm_cpu_heap_alloc` sets `compact_stress_due` every 128
successful allocations; `COMPACT_IF_DUE`, at the start of each `NEXT()`, then compacts
between two instructions, the frame synchronised, outside any nested call and with
collections not suspended ([12.9](#129-testing-and-measuring)).

**Refusal.** `kqvm_gc_compact` refuses, moving nothing:
- under a nested call (`nested_call_depth > 0`: `reflect.invoke`, FFI callback,
  initialisation of a `.kqd`), because the C frames of the calling native may hold heap
  offsets;
- when collections are suspended (`gc_suspended`).

## 12.7 Invariants to preserve

- **Every root is rewritten.** A new address kept in C by the CPU must be handled in
  `kqvm_compact_visit_roots` (rewritten by `kqvm_root_c_address`, or by
  `kqvm_root_value_in_c` if it carries a tag), in addition to being a collection root: a
  root that collection sees and compaction does not rewrite designates a moved object.
- **A value carries its type.** Never store a heap address under an integer tag (it would
  not be rewritten), nor an integer under a reference tag (it would be rewritten if it
  falls in a moved block).
- **A global is rewritten only by the root.** An actor never holds an object of its heap
  through a global (12.3).
- **A new kind of heap slot** must be classified (precise, ambiguous, none) in
  `kqvm_walk_classify`, and a new kind of root in `kqvm_root_classify`. When in doubt,
  ambiguous: pinning costs a little fragmentation, never correctness.
- **Never set `alloc_may_compact` around code that keeps, from one allocation to the
  next, a heap offset that is neither in a register, nor on the stack, nor re-read after
  the allocation.** Compaction would move the object under the C variable.
- **An instruction that compacts and replays itself has written nothing before its
  allocation** (`COMPACT_RETRY_OR_FAULT`): it restarts from its first word and re-reads
  its slots. An instruction that writes before allocating cannot use the macro.
- **An instruction that allocates synchronises the frame first** (`SYNC()`): compaction
  rewrites the slots that `kqvm_vm_stack_walk` finds through `vm->base` and `vm->fn`, and
  the instruction reloads `base` and `fn` afterwards.
- **A native is declared pure only if it can run twice**: it consumes no input, writes
  nothing outside, keeps no C state from one call to the next and runs no Koloq code.
- **PATCH precedes MOVE**, and the layout precedes PATCH.
- **The end of the heap stays zero** after each compaction.

## 12.8 The debugger and compaction

- A data breakpoint pins the watched object (`kqvm_debug_gc_pins`): its address is held by
  the client, in the `dataId`. For an array element, the array header is pinned too, to
  follow the array when it grows. Collection treats these same objects as live.
- A `memoryReference` already sent to the client for an object that is **not** pinned
  becomes wrong if the object moves. The VM cannot correct it.

## 12.9 Testing and measuring

| Tool | Role |
|---|---|
| `bin/kqvm_compactstress` | `-DKQVM_GC_COMPACT_STRESS=128`: a compaction becomes due every 128 allocations and runs at the next safe point; one of the gate's conformance sweeps ([19](19-tests.md)) |
| `bin/kqvm_asan_compactstress` | the same under ASan, with GC stress and heap validation (`KQVM_HEAP_VALIDATE`); run on demand |
| `tests/test_gc_compact.c` | unit tests of PLAN, PATCH and MOVE: roots rewritten, an actor's globals left alone, pinning of a compaction entered from inside, `map` entry by `val_kind`, refusal outside a safe point |
| `bin/test_vm_gc_compactstress`, `bin/test_vm_objects_compactstress`, `bin/test_vm_views_compactstress` | programs written in C on the VM, under GC and compaction stress: a frame slot that compaction does not rewrite, or a C variable of an instruction that keeps an address across an allocation, shows up |
| `tests/vm/lang/programs/*compaction*` | corpus programs: fragmented heap, array growth and slices, `reflect.Any`, `serialize` decoding, objects held by `.kqd` code |

**The safe point of the stress binary** is taken in `NEXT()` (`COMPACT_IF_DUE`), between
two instructions, outside any nested call and with collections not suspended. It first
synchronises `vm->base`, `vm->fn` and `vm->pc` (`SYNC()`): the current frame is that of
the **next** instruction, whose pc is used to choose the live composite locals. A call
sets up its window and its frame in one go (`ENTER_CALL`): there is no intermediate state
between two instructions. A real compaction never goes through it: it starts from inside
an instruction or a native.

**`KQVM_COMPACT_REPORT=<file>`** appends one line per compaction:

```
compact blocks=… pinned=… unknown=… stack_fallback=… debugger=… heap_ambiguous=… untyped=…
        live_frame=… walk_failed=… moved=… rewritten=… heap_used … -> … actor=…
```

Then, where relevant, the place where the stack walk gave up and the types behind the
`untyped` and `ambiguous` pins.

**Orders of magnitude** (`bench/programs/bench_compact_pause.kq`): about **5 ms per MB
moved**, that is 3 to 4 times a full collection of the same heap, which it includes.
