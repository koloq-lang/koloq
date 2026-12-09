# 11. Garbage collector: collection

> **In short.** Each heap is managed by a **generational mark-and-sweep** collector: it
> marks everything reachable from the roots, then frees what is not. The roots are
> **exact**: each frame slot, each value of the stack or of a global is read with its type,
> and only a typed reference is followed. Objects are kept in three generations (young,
> mature, old) so that frequent collections sweep only recent objects. Compaction, which
> moves objects to defragment the heap, is the subject of [chapter 12](12-compaction.md).

| | |
|---|---|
| **Code** | `include/kqvm/gc.h`; `src/gc/gc.c` (accounting, thresholds, sweeping); `src/gc/trace.c` (roots, marking, collection cycles); `kqvm_vm_stack_walk` and `kqvm_vm_walk_frame` in `src/core/cpu.c` (the frames); `kqvm_cpu_heap_alloc` in `src/core/runtime.c` |
| **Prerequisites** | [02 Memory](02-memory.md) (object header, frame slot), [03 Types and RTTI](03-types-and-rtti.md), [06 Calls and frames](06-calls.md), [10 Allocator](10-allocator.md) |

---

## 11.1 Overview

A collection always runs in two steps: **mark**, then **sweep one generation**.

```mermaid
flowchart LR
    A["Allocation<br/>(kqvm_cpu_heap_alloc)"] -->|young threshold reached| Y[Young collection]
    Y -->|"8 young collections"| M[Mature collection]
    M -->|"8 mature collections"| O[Old collection]
    A -->|heap full| F[Full collection]
    subgraph ONE ["One collection"]
        direction TB
        R[Clear the marks] --> S[Mark from the roots] --> B[Sweep the target generation]
    end
```

There is one heap per actor, and so one collector per actor: a collection concerns only
the heap of the actor that allocates, and its own CPU runs it. No other actor is stopped
(see [15 Actors](15-actors.md)).

## 11.2 What the collector reads in each object

Every heap object starts with a 16-byte header. The collector needs nothing else: no side
table, no "already visited" set.

```
 byte 0           4             8              12     13     14            16
       ┌──────────┬─────────────┬──────────────┬──────┬──────┬─────────────┬───────────────
       │ type_id  │ block_size  │ payload_size │ gen  │ mark │ gc_survived │ payload…
       └──────────┴─────────────┴──────────────┴──────┴──────┴─────────────┴───────────────
```

| Field | Role for the GC |
|---|---|
| `type_id` | The **dynamic** type of the object. The tracer always reads it here, never in the declared type of the reference: a field typed `Base` that holds a `Derived` is traced as a `Derived`. |
| `block_size` | Lets the heap be walked block by block, from one header to the next. |
| `generation` (`gen` in the diagram) | 0 young, 1 mature, 2 old. |
| `mark` | Mark bit. It also serves as a cycle guard: an object already marked is not walked again. |
| `gc_survived` | Number of collections of its generation the object has survived; reset to 0 at each promotion. |

## 11.3 Generations and triggering

An object is born **young**. After surviving **2** collections of its generation
(`KQVM_GC_PROMOTION_THRESHOLD`), it is promoted to the next one (young → mature → old).

| Collection | Function | Triggered when… | Sweeps |
|---|---|---|---|
| Young | `kqvm_gc_collect_young` | `allocation_since_gc` reaches `young_gc_threshold` | young objects |
| Mature | `kqvm_gc_collect_mature` | 8 young collections have run since the last mature one | mature objects |
| Old | `kqvm_gc_collect_old` | 8 mature collections have run since the last old one | old objects |
| Full | `kqvm_gc_collect_all` | an allocation fails even after a young collection | all three generations |

Collections cascade: the young collection that reaches the count of 8 calls the mature
collection, which may call the old one. Each one does its own marking.

**The young threshold adapts after each young collection**
(`kqvm_gc_adapt_young_threshold`):

```
threshold = 10 000 + live_objects
threshold ≤ 64 MiB / average_object_size      (nursery budget, in bytes)
threshold ≥ 10 000
```

The first term makes the cost amortised: a collection costs O(heap), and there is one
every `10 000 + live` allocations. The cap limits, **in bytes**, the garbage that piles up
between two collections. The average size is measured over the whole run
(`total_allocated / allocation_count`).

> **A young collection is not cheaper to mark.** There is no write barrier: the VM does
> not know which old objects point to young ones. Each collection therefore resets every
> mark (`kqvm_gc_reset_all_marks`) and walks the **whole** reachable graph. Only sweeping is
> limited to the target generation. What makes generations useful here is frequency:
> mature and old collections are rare.

## 11.4 Marking

### The roots

`kqvm_gc_collect_roots` clears every mark, then marks from these sources, in this order:

```mermaid
flowchart TB
    Z["kqvm_gc_reset_all_marks"] --> R1
    subgraph CPU ["1. kqvm_gc_scan_registers"]
        R1["Registers of kqvm_cpu_t, by their tag<br/>(all except FP and SP)"]
        R2["last_uncaught_exc_addr,<br/>pending_wait_native_value"]
        R3["Actor instance<br/>self_actor->instance_addr"]
    end
    subgraph Stack ["2. The stack: kqvm_gc_walk_stack"]
        R4["cpu->stack_walk = kqvm_vm_stack_walk:<br/>frames of vm->calls and current frame,<br/>vm->regs (EXC, parked exceptions),<br/>tagged region of a native or a helper"]
        R5["Conservative fallback, if a tagged region<br/>cannot be read: kqvm_gc_scan_stack_conservative"]
    end
    R6["3. Globals: kqvm_gc_scan_globals<br/>(RTTI table of the program and of the loaded libraries)"]
    R7["4. CPU vtable cache,<br/>then native root stack native_roots[]"]
    R8["5. Objects watched by the debugger<br/>(KQVM_ENABLE_DEBUG build)"]
    CPU --> Stack --> R6 --> R7 --> R8
```

**A root is followed by its type, never by its value.** An integer that happens to equal
a heap address stays an integer. What the collector does with a register value, a frame
slot or a tagged slot (`kqvm_gc_mark_root_value`):

| Tag of the value | What the collector does |
|---|---|
| `string` | marks the object and stops (a string holds no reference) |
| user type by reference: class, array, `pointer<T>`, typedef to one of them | marks the object designated, then walks its content by the `type_id` of **its header** |
| `OBJREF` (20) | marks the object designated, whatever its type, by its header |
| `address` (15) | **nothing: an `address` is opaque as a root** |
| `INTERIOR` (19) | nothing: the slot that holds the array holds the object |
| struct, tuple, variant (frame slot or tagged slot) | walked **in place**, field by field |
| `future<T>`, value of an actor class | **nothing**: it is an identifier (1, 2, 3…), not an address (`kqvm_rtti_holds_id`). Following it would write the mark bit wherever the number falls |
| enum, typedef to a number | nothing: a value, not an address (`kqvm_rtti_is_reference_field`) |
| any other primitive (integers, floats, `bool`, `char`, `actor_ref`…) | nothing |

An empty frame slot carries tag 0 (`int8`): it retains nothing.

**Why `address` is opaque.** An `address` in a root may designate a stack slot (`lea`), a
global (`leag`), host memory, or hold a function reference (`loadfn`,
[6.9](06-calls.md#69-function-references-and-modules)): none of these is a heap object. An address **inside** an object
carries `INTERIOR`. A whole object is always held by a typed root: its class, its array,
its `pointer<T>` (the tag that `newobj` gives to the block of a composite,
`kqvm_cpu_alloc_tag`), or `OBJREF`. The rule holds for roots only: an `address` **field**
in the heap, a vtable slot and an `address` **global** are still followed by the header of
the object they point to.

The `self` of an actor message is stored under `address` in slot 0 of the window
([15](15-actors.md)): the instance is not held by that slot but by
`self_actor->instance_addr`, marked with the registers.

**`OBJREF`: the temporary root of C code.** A native that allocates twice must hold its
first object during the second allocation. It writes it into its reply slot (the tagged
region of natives, [6.6](06-calls.md#66-natives-the-adapter)), under the tag `OBJREF`: a reference to the
**start** of a heap object, whatever its type. This tag exists only at run time and no
compiler emits it. Natives of `lang.reflect` and of the FFI, and `root_map_create`, use
it; the latter keeps the slot's tag if the caller reserved it under a user type
(`__koloq_map_ptr`).

**The native root stack: when there is no slot.** C code that allocates outside a native
has no reply slot. This is the case of `kqvm_vm_throw_named` (`cpu.c`), which creates the
exception then the string of its message, and of the construction of runtime exceptions.
It pushes the object onto `cpu->native_roots[]` (`kqvm_cpu_root_push`, which returns the
index), allocates, reads the object back through `kqvm_cpu_root_get` (compaction may have
moved it), then removes it (`kqvm_cpu_root_pop`). The stack holds `KQVM_MAX_NATIVE_ROOTS`
(16) object-start addresses; `push` returns -1 when it is full, and the caller gives up
the second allocation rather than doing it without a root.

The role of each source:

- **Registers of `kqvm_cpu_t`.** They are not the program's machine: they are those of the
  native and syscall convention ([6.6](06-calls.md#66-natives-the-adapter), [6.7](06-calls.md#67-syscalls)). The
  reply of an actor wait arrives there (`KQVM_WAIT_REG`), a syscall writes its result
  there. All are read by their tag, except FP and SP. `r_base[]` is read too
  (`kqvm_gc_interior_base`): no code fills it, all its entries are 0.
- **`last_uncaught_exc_addr`, `pending_wait_native_value`.** The exception that ended the
  last message without being caught is still read by the reply and by `onError`; the
  value that a blocking native produced on its own thread waits there until the native is
  called again.
- **Actor instance.** When an actor restarts, the new instance is held only by
  `instance_addr` until a message receives it as `self`.
- **Globals.** Each entry of the globals table (the program's, then that of each loaded
  `.kqd`) is marked by its declared type (`kqvm_gc_mark_global`). A `string`, `address` or
  reference-type global is decoded and followed. A global that is a composite by value
  (struct, tuple, variant) is stored in place: its fields are walked at the global's
  address, without a header test, like any inline composite. Globals belong to the root's
  heap: an actor's collection does not read them, nor does its compaction
  ([12.3](12-compaction.md#123-pinning)).
- **Vtable cache.** `kqvm_cpu_get_or_build_vtable` builds in the heap the vtable that the
  runtime puts in an exception it creates itself; it is referenced only by
  `cpu->vtable_cache_addr[]`. The VM's vtables (`vm->vtables`, [08](08-classes.md)) are in
  C memory and are not roots.
- **Native root stack.** An object that C code holds between two allocations (above),
  marked by `kqvm_gc_mark_object`.
- **Debugger.** An object watched by a data breakpoint stays alive: its address is held by
  the client ([12.8](12-compaction.md#128-the-debugger-and-compaction)).

#### The stack: the VM frames

`kqvm_gc_walk_stack` hands each stack value to a **sink** (`kqvm_gc_stack_sink_t`) with its
type and the address of its bytes. The collector plugs its marking sink into it
(`kqvm_gc_stack_mark_sink`); compaction plugs its own ([12.3](12-compaction.md#123-pinning)).
When `cpu->stack_walk` is set, which is the case of every CPU the VM runs on
(`kqvm_vm_init`, `kqvm_vm_init_actor`), the walk is the VM's, `kqvm_vm_stack_walk`
(`cpu.c`). Otherwise (a work CPU of a transfer, a test), only the tagged slots of
`[SP, stack_top)` are read (`kqvm_gc_walk_tagged_region`).

`kqvm_vm_stack_walk` reads, in this order:

1. **The calling frames**, from the most recent to the oldest: each entry of
   `vm->calls[]` gives the base, the function and the `ret_pc` of a frame
   ([6.2](06-calls.md#62-callinfo-the-call-stack)).
2. **The current frame**: `vm->base`, `vm->fn`, `vm->pc`. An instruction that may allocate
   first synchronises these three fields (`SYNC()`, [5.7](05-execution.md#57-safe-points)).
3. **The reserved slots `vm->regs`**: EXC (`regs[0]`) and the exceptions parked during a
   `finally` (`regs[1..15]`, [09](09-exceptions.md)), each by its tag.
4. **The tagged region of a native** `[native_sp, stack_top)` during a native call: the
   arguments the adapter placed there and the reply slot ([6.6](06-calls.md#66-natives-the-adapter)), read
   slot by slot (`kqvm_gc_walk_tagged_region`).
5. Otherwise, **the region of a runtime helper** `[SP, rest_sp)`: a C function of the
   runtime called under an instruction (the trace of an exception raised by a `cast`)
   roots what it builds on the tagged stack, below `SP`. `rest_sp` is the `SP` at the time
   `kqvm_vm_run` started.

```
 high addresses
   ┌───────────────────────────────────────┐ ◄─ stack_top
   │ reply of a native (64 bytes)          │ ┐ tagged region of natives:
   ├───────────────────────────────────────┤ │ [native_sp, stack_top); the
   │ vm->regs: 16 slots, EXC at the bottom │ │ arguments are written below the
   │                                       │ ┘ reply, over these slots
   ├───────────────────────────────────────┤ ◄─ vm->stack + stack_slots
   │              (free)                   │
   ├───────────────────────────────────────┤ ◄─ vm->base + fn->frame_size
   │ current frame                         │   walked whole
   ├───────────────────────────────────────┤ ◄─ vm->base = caller base + A + 1
   │ calling frame (slots 0..A)            │   walked up to the callee's base,
   │                                       │   and beyond the callee's end
   ├───────────────────────────────────────┤ ◄─ calls[d].base
   │ …                                     │
   └───────────────────────────────────────┘ ◄─ vm->stack (stack_base aligned on 16)
 low addresses
```

**A slot is handed over only once.** A callee's window starts in the caller's frame, at
slot `A + 1` ([6.1](06-calls.md#61-the-window)): the two frames overlap. `kqvm_vm_walk_frame`
therefore walks only the slots a calling frame owns (`kqvm_vm_frame_owns`): those below the
base of the next frame (`limit`), and those beyond the end of all the frames above it
(`upper`), up to its `frame_size`. A slot handed over twice would be marked twice without
harm, but compaction would translate its address twice. A slot of the caller beyond the
callee's window belongs to no other frame: it is walked with the caller.

**A slot by its tag, a composite by the function's table.** A frame slot is handed over
with its tag and the address of its 8 value bytes (slot + 8). The payload slots of a
composite by value carry no tag ([2.3](02-memory.md#23-the-frame-slot-kqvm_slot_t)): their first word would be
read as a tag. `kqvm_vm_walk_frame` therefore first reads the function's locals
(`fn->locals`): a local of a composite type **live at the frame's pc**
(`start <= pc < end`, or a parameter, live over the whole function) covers its tag slot
and its `⌈width / 16⌉` payload slots, and it is handed over as a composite at the address
of its payload. The pc of a calling frame is the word of the call (`ret_pc - 1`). A
tagged slot of a composite that the table does not declare (a hand-written program) is
handed over the same way, and its payload slots skipped. An empty slot (tag 0) or
`KQVM_SLOT_CONTINUED` is ignored.

**Nested runs.** A native that runs Koloq code (`lang.reflect`, an FFI callback, the
initialisation of a `.kqd`) does so through `kqvm_vm_nested_call`, which adds an entry to
`vm->calls` above the native's frame and whose return lands on the sentinel word
([6.8](06-calls.md#68-calling-koloq-code-from-c)). The caller's frames stay in `vm->calls`: the walk sees them
without extra context. During the nested run, `native_sp` is 0: the tagged region of the
native that started it is not walked (the values it received are still in its caller's
slots).

**Bounds.** A frame has at most 255 slots (`frame_size` is a `uint8_t`); depth is bounded
only by `vm->calls`, which grows on demand.

**The conservative fallback.** A tagged-region slot that cannot be read (tag unknown to
the table, zero size, slot that overflows) makes the walk return 0, after the frames and
`vm->regs` have been handed to the sink. The collector increments
`stats.stack_walk_fallbacks` and switches, for this collection, to
`kqvm_gc_scan_stack_conservative`: each 8-byte word from `SP` (the `SP` of the native
convention) to `stack_top`, read every 2 bytes (the value of a tagged slot starts 2 bytes
after its tag), is retained if it equals **exactly** the start of a live object. The
answer comes from `kqvm_heap_resolve_object_type`
([10.8](10-allocator.md#108-validating-an-address-kqvm_heap_resolve_object_type)), exact through a walk of the blocks: the fallback may
retain one object too many, never write a mark into data. This is the collector's only
conservative path; the counter must stay at 0.

### Walking an object

`kqvm_gc_mark_object` marks the object designated, reads its type in its header, then
`kqvm_gc_scan_content` walks its content:

| Kind | What is walked |
|---|---|
| `string` | nothing (no reference inside) |
| Class | word 0 (followed like an `address` field: the vtable word the VM sets, `KQVM_VTABLE_WORD`, is a small integer outside the heap and marks nothing; the vtable of the runtime cache, in the heap, is marked), then the parents' fields, then its own fields; for `reflect.Any`, also the `_addr` word |
| Struct, tuple | each field |
| Array | each element; for an INDIRECT array, also the element buffer (marked, not walked as an object: its header carries the element type) |
| Variant | the active arm only (tag 0: none) |
| `map` entry | the key, the `next` link, and the value if `val_kind` is a reference kind |
| Typedef | the type it designates |

**The marker reads the header of what it follows, it does not search for it.**
`kqvm_gc_try_mark_header` only does `kqvm_heap_object_type_at`: bounds, alignment, header,
free block refused. It then sets `mark = 1` **in that header**. A typed reference must
therefore be an object start by construction. One single exception, the **view** of an
object as one of its following parents (model B, [08](08-classes.md)): when the address
is not an object start, `kqvm_gc_mark_object` reads the hidden word it designates
(`kqvm_heap_object_start`) and marks the whole object. Four rules guarantee the rest:

- **Every window is zero on entry.** A call zeroes the callee's slots from the one after
  its parameters up to its `frame_size` (`ENTER_CALL`, [6.1](06-calls.md#61-the-window)); the
  entry frame (`kqvm_vm_init`), that of a message (`kqvm_vm_actor_setup_message`) and that
  of a nested call (`kqvm_vm_nested_call`) are zeroed the same way. A slot never holds the
  bytes of a previous frame; a slot reused within the same function holds at worst a
  still-valid reference, which retains its object a little too long.
- **An interior address carries its tag**, `INTERIOR`: only `itemaddr` produces one. The
  marker ignores it; the slot that holds the array holds the object. `lea` and `leag`
  return an `address` (a stack slot, a global), opaque.
- **An in-place composite is never offered to the header test.** A struct field, an array
  element, a variant arm, a composite in frame slots are walked in place
  (`kqvm_gc_mark_field` calls `kqvm_gc_scan_content`): they have no header, and the bytes
  before them would be read as a header.
- **A `map` entry is read by its `val_kind`** (`kqvm_gc_scan_map_entry`, `map_layout.h`).
  Its RTTI declares `value` as a pointer, but the word holds the value itself: a number
  for a `map<string, int32>`.

A word nobody vouches for (conservative fallback, debugger, reflection on a bare
`address`) never goes through the header test: it goes through
`kqvm_heap_resolve_object_type`.

**A field is either a reference or a composite stored in place.** The rule is that of
`kqvm_rtti_field_storage_size`, shared with object layout; `kqvm_rtti_is_reference_field`
gives its precomputed answer per type:

```
field of type…              stored as…                     the tracer…
─────────────────────────   ────────────────────────────   ─────────────────────────────
struct, tuple, variant      its value, in place            walks its fields in place
enum                        4 bytes                        ignores it
primitive                   its value                      ignores it (except string/address)
everything else             an 8-byte reference            follows the pointer
(class, array, map…)
```

Fields are aligned on 4 bytes; in a class, word 0 is the vtable and the parents' fields
precede the class's own.

> **Trap.** "Everything else" includes typedefs: `map<K,V>` is a typedef to a pointer. A
> test that enumerated the reference kinds (class, array…) instead of starting from the
> storage rule would miss maps stored in a field.

## 11.5 Sweeping

`kqvm_gc_sweep_generation(mem, gc, gen)` walks the **whole** heap once, block by block, but
acts only on the objects of the target generation:

```mermaid
flowchart LR
    B{"object of the<br/>target generation?"} -->|no| N[ignored]
    B -->|yes| M{marked?}
    M -->|no| L["added to the list<br/>to free"]
    M -->|yes| S["mark cleared<br/>gc_survived + 1<br/>possible promotion"]
    L --> P["2nd pass:<br/>kqvm_heap_free on each offset"]
```

**Two passes, never one.** Freeing a block during the walk would merge it with a free
neighbour the walk has not reached yet; the cursor (`+= block_size`) would then land in
the middle of a merged block.

**A full collection sweeps from the oldest generation to the youngest.** Sweeping clears
a survivor's mark *and* promotes it in the same pass. In the reverse order, the mature
sweep would receive freshly promoted young objects, with their mark cleared, and would
free them while they are alive.

## 11.5 bis Finalizers: native state freed with its object

A native whose state lives in C (an OpenSSL context of `crypto.Hasher`) cannot put it in
the heap, and the VM alone does not know when the Koloq object that holds it dies. The
**finalizer registry** (`gc.h`, `gc.c`, `kqvm_gc_final_*`) ties these states to their
object:

- **One registry per heap** (`kqvm_gc_t.finals`, open addressing), keyed by the payload
  offset of the owning object, with the kind of the state and its handle. A kind
  (`KQVM_GC_FINAL_*`) has its release function, set by its module's init
  (`kqvm_gc_final_set_kind`).
- **The native registers the object** (`kqvm_gc_final_add`): for `crypto`,
  `crypto_hash_bind` (`0x0F0D`), which `Hasher.init` and `reset` call with `self`.
  Registering an object already registered first releases its old state (a `reset`).
- **Sweeping** calls `kqvm_gc_final_on_free` on each block it frees, when the registry is
  not empty: the entry goes with the object, and its state is queued to be released
  later (`final_pending`, below). **Compaction** moves each entry with its
  object (`kqvm_gc_final_move`, after the roots are patched). **Destroying a heap**
  (`kqvm_mem_destroy`: an actor that stops) releases everything left.
- Only the heap's thread touches its registry: no lock. The release function, for its
  part, takes its module's lock.

**The owner is a class instance, never an array it would hold.** Assigning an array to a
field **copies** it: a token registered and then stored in a field dies at once, and the
state with it (a `Hasher` kept alive would lose its state).

**A state counts its owners.** A copy of a registered object (`mov`, `clone`, a message to
another actor, the `val` of a module that an actor reads) is registered in turn by the
deep copy (`kqvm_gc_final_copy`, `deepcopy.c`), and the kind counts one more (`retain`);
each owner freed by the collector removes one (`release`), and the module releases the
state only at the last one. Without this, a connection moved into the actor that serves it
(`net.http`) would be closed when the original, left in the `accept` loop, is collected. A
single lock guards the registries of all heaps (a copy reads another heap's registry);
`retain` and `release` run outside it.

**Sweeping releases nothing itself**: it puts the state in a queue of the heap
(`final_pending`), drained on entry to the next native call (`kqvm_vm_call_native`) and
when the heap is destroyed (`kqvm_gc_final_drain`). A sweep runs in the middle of an
allocation, which a native may make while holding its module's lock: releasing there would
take that lock again and deadlock.

**The kinds** (`KQVM_GC_FINAL_*`): the `Hasher` of `crypto` (`crypto_hash_bind`), the
sockets of `net` (`Socket`, its readers and writers), the files of `io.file` (`File`);
the children of `process` (`Child`, `ChildStdin`, `ChildStdout`: their pipes closed, the
process left alive), the `tls` sessions (`TlsSocket`, its readers and writers: the `SSL`
freed without `close_notify`, the session itself holding a share of its `net` socket).
The classes of `net`, `io.file`, `process` and `tls` register through the generic native `root_native_own`
(`0x0527`: `owner`, `kind`, `handle`) in their `init`. An explicit `close()` closes for
all owners; the last `release` then finds the slot already closed. `crypto` reuses its
slots and puts the generation in the high 32 bits of a handle; `net` and `io.file` never
reuse an index: a stale handle never designates another object's state.

Test: `tests/lang/modules/crypto/programs/hasher_finalize.kq` (thousands of objects freed
while another one goes through a collection and a compaction), under the four VMs of the
sweeps.

## 11.6 When collection runs: `kqvm_cpu_heap_alloc`

The allocator (`kqvm_heap_alloc`) knows nothing of the roots: it receives only the memory.
Every opcode or native that allocates therefore goes through `kqvm_cpu_heap_alloc`, which
chains:

```mermaid
flowchart TB
    S([allocation requested]) --> G{"gc_suspended?"}
    G -->|yes| A0["allocate without collecting<br/>(failure recorded in suspended_alloc_failed)"]
    G -->|no| T{"automatic collections enabled<br/>and young threshold reached?"}
    T -->|yes| Y0[young collection] --> A1
    T -->|no| A1[allocate]
    A1 -->|ok| OK([address])
    A1 -->|failure| Y1[young collection] --> A2[allocate]
    A2 -->|ok| OK
    A2 -->|failure| C[full collection] --> A3[allocate]
    A3 -->|ok| OK
    A3 -->|failure| K{"alloc_may_compact?"}
    K -->|yes| CP["compact (ch. 12)"] --> A4[allocate]
    A4 -->|ok| OK
    A4 -->|failure| X
    K -->|no| X(["heap exhausted:<br/>kqvm_cpu_signal_heap_exhausted"])
```

When everything has failed, `kqvm_cpu_signal_heap_exhausted` sets `heap_exhausted` (and
`has_pending_yield`) and the allocation returns 0. The VM instruction that was allocating
sees this 0: it compacts and replays from its first word, at most twice in a row
(`COMPACT_RETRY_OR_FAULT`, [12.6](12-compaction.md#126-when-compaction-runs)), then faults; `main.c` then
prints `kqvm: out of heap at opcode 0x.. in <fn> at word <n> -- retry with a larger
--heap-size`. Under `gc_suspended`, the failure is not signalled: it is recorded in
`suspended_alloc_failed`, the caller first abandons its work, then signals it itself.

Three rules follow:

1. **Collect before allocating, never just after.** The object just allocated is not yet
   held by any root: a collection at that moment would free it.
2. **Never keep an allocated object in a C variable and then allocate again before storing
   it in a root.** The collector ignores the C stack: the second allocation may trigger a
   collection that frees the first object. A native stores the first object in its reply
   slot, and **never under the `address` tag**, which retains nothing: under the slot's
   type, or under `OBJREF`.
3. **A copy that creates several objects before linking them suspends collections**
   (`cpu->gc_suspended`): `clone`, the `serialize` decoder, transfers between actors. The
   objects being copied are held only by C tables.

## 11.6 bis An idle actor

A collection is triggered only by allocating. An actor that has finished its work and
waits no longer allocates: what its last messages left would stay in its heap as long as
it lives, like the pages freed by its young collections, which give nothing back to the
system. The unit actors of `kqc`, about a hundred alive together waiting for the driver to
ask for their result, would keep 893 MB resident on `kqtc` this way.

The scheduler's worker thread (`rt_scheduler.c`) therefore collects an actor's heap
**when its message is done and its mailbox is empty**, before handing it back:

- only if it is neither stopped, nor waiting (`YIELDED`), nor faulted, nor due to restart;
- only if `kqvm_gc_idle_collection_due` says so: since the last collection that gave pages
  back (mature, old or full, `kqvm_gc_mark_pages_given`), the actor has allocated at least
  `KQVM_GC_IDLE_MIN_BYTES` (1 MB) **and** twice what survived it. The cost of these
  collections follows what the actor allocates: an actor that holds 300 000 strings and
  answers 30 000 small messages loses 3 % to it;
- a **full** collection (`kqvm_gc_collect_all`), the only one that gives back most of it:
  on `kqtc`, a young collection followed by giving the pages back only goes down to
  698 MB, a mature one to 809, the full one to 559;
- the scheduler lock released during the collection; the actor stays on the thread
  (`sched_running`), nobody else touches its heap. A stop or a restart requested in the
  meantime is handled just after, a message that arrived in the meantime by the mailbox
  re-read that follows;
- the native states the collection frees are released at once (`kqvm_gc_final_drain`): the
  actor may not call a native again for a long time.

The heap of a **stopped** actor is given back whole as soon as it waits for nothing
(`kqvm_actor_release_heap`); the single-thread path (`kqvm_actor_drive`, the unit tests)
does not collect when idle.

## 11.7 Interfaces

| Interface | Use |
|---|---|
| Module `lang.gc` (`collect`, `collect_generation`, `compact`, `stats`, `enable`, `disable`, `is_enabled`, `set_young_threshold`) | API of Koloq programs, through native calls (see [14](14-native-catalogue.md)). `disable()` turns off automatic collections, not those that avoid heap exhaustion. |
| `syscall d, a, b` with `R[d] = 0x10` | Low-level interface of `.kqa` programs (`kqvm_exec_syscall_gc`): `R[a]` is `0`–`3` full/young/mature/old collection, `10` compaction, `20` statistics. The number of objects freed (or moved, for `10`) is written into the `kqvm_cpu_t` register of index `R[b]`, which `kqvm_vm_syscall` copies into slot `d` ([6.7](06-calls.md#67-syscalls)). |

No instruction frees an object: only sweeping, and the `map` natives for their own blocks,
call `kqvm_heap_free` ([10.6](10-allocator.md#106-freeing-kqvm_heap_free)).

In the statistics (`kqvm_gc_stats_t`), `total_allocated` and `total_freed` count only the
requested payloads, not the headers nor the slack of the blocks. `stack_walk_fallbacks`
counts the collections that went through the conservative fallback.

## 11.8 Invariants to preserve

- Everything that allocates goes through `kqvm_cpu_heap_alloc`, and `kqvm_heap_alloc` is
  called only through it.
- Only the allocator calls `kqvm_gc_on_alloc`, `kqvm_gc_on_free` and `kqvm_gc_on_grow`: no
  allocation escapes the accounting.
- **A value carries its type.** Never store an object start under the `address` tag in a
  frame slot, a register or a tagged slot and count on it to retain the object: it
  retains nothing. Never store an interior address under a reference tag: the marker
  would read data as a header and write the mark into it.
- **Every window is zeroed on entry**, from the slot after the parameters: a slot that
  held the bytes of a previous frame would be followed as a reference. A new path that
  sets up a frame (like `kqvm_vm_actor_setup_message` or `kqvm_vm_nested_call`) does the
  same.
- **Every composite by value in slots is declared** in its function's locals table, with
  its live range: otherwise its payload slots are read as tagged slots, and a word of its
  data as a tag.
- **A frame slot is handed to the sink only once** (`kqvm_vm_frame_owns`): compaction
  rewrites what it is handed, and would translate twice a slot handed over twice.
- **An instruction that may allocate synchronises `vm->base`, `vm->fn` and `vm->pc`
  first** (`SYNC()`): the walk reads the current frame in `kqvm_vm_t`, not in the local
  variables of `kqvm_vm_run`.
- Every nested run goes through `kqvm_vm_nested_call`, which pushes an entry onto
  `vm->calls`: the caller's frames stay roots.
- Everything a native places in the tagged region carries a tag whose size
  `kqvm_gc_slot_size` knows; an unknown tag makes the walk give up (counted in
  `stats.stack_walk_fallbacks`).
- A new root source (an object the CPU keeps in a C field) must be added to
  `kqvm_gc_collect_roots` **and** rewritten by compaction (`kqvm_compact_visit_roots`,
  [12.3](12-compaction.md#123-pinning)).
- The tracer and object layout share the same field storage rule
  (`kqvm_rtti_field_storage_size`). Never write a copy of it.
- A full collection sweeps old, mature, then young.

## 11.9 Testing the collector

A missing root shows only if a collection falls at the wrong moment, which almost never
happens with normal thresholds. The stress binaries force these moments (details in
[chapter 19](19-tests.md)):

| Tool | Effect |
|---|---|
| `bin/kqvm_gcstress` | `-DKQVM_GC_STRESS=64`: a young collection every 64 allocations, threshold frozen |
| `bin/kqvm_asan_gcstress` | the same under ASan and UBSan: an access to an already freed block is named instead of ending in SIGSEGV |
| `bin/kqvm_asan_compactstress` | GC and compaction stress under ASan, with `KQVM_HEAP_VALIDATE`: each marking of a typed reference and each frame slot that holds a reference are checked against the object-start table ([10.9](10-allocator.md#109-diagnostics-kqvm_heap_validate)) |
| `tests/test_vm_gc.c` (`bin/test_vm_gc`, `_stress`, `_compactstress`, `_asan`) | the VM's roots on programs written in C: objects held by an array in a slot, a string held by the field of a struct by value, values kept across a callee's allocations, model B views |
| `tests/test_gc_roots.c` | one root per source: register, pending native value, tagged slot, conservative fallback, global, global struct walked in place, identifier not followed, cached vtable, opaque `address` |
| `tests/test_gc_trace.c`, `test_gc_sweep.c`, `test_gc_collect.c`, `test_gc.c` | object walk, sweeping, cycles, accounting |

`KQVM_TRACE_GC` (environment variable) makes `kqvm_vm_stack_walk` write, on each walk, the
depth and the function of each frame.

Rerun after any change to what the compiler leaves in the slots or to what the collector
traces.
