# 10. Allocator

> **In short.** Each heap is a zone of the arena cut into contiguous **blocks**. A block
> carries a 16-byte header and a copy of its size at the end (footer), which makes it
> possible to go from a block to both its neighbours in O(1). Free blocks are kept in
> **64 segregated lists** by size class. When no free block fits, the allocator carves a
> new block at the end of the zone already in use. Every allocation returns a zeroed
> payload.

| | |
|---|---|
| **Code** | `include/kqvm/memory.h`, `src/core/memory.c`; `kqvm_obj_header_t` and `KQVM_HEAP_FREE_TYPE_ID` in `include/kqvm/types.h` |
| **Prerequisites** | [02 Memory](02-memory.md) (arena, object header), [11 The collection](11-garbage-collector.md) (which calls the allocator) |

---

## 10.1 Layout of a block

```
 header_offset                         payload_offset = header_offset + 16
 │                                     │
 ▼                                     ▼
 ┌──────────┬────────────┬──────────────┬─────┬──────┬─────────────┬──────────────────────┬─────────┬───────────┐
 │ type_id  │ block_size │ payload_size │ gen │ mark │ gc_survived │ payload              │ slack   │ footer    │
 │ u32      │ u32        │ u32          │ u8  │ u8   │ u16         │ (payload_size bytes) │         │ u32 =     │
 │          │            │              │     │      │             │                      │         │ block_size│
 └──────────┴────────────┴──────────────┴─────┴──────┴─────────────┴──────────────────────┴─────────┴───────────┘
 0          4            8              12    13     14            16                                ▲
                                                                                block_size - 4 ──────┘
 ◄──────────────────────────────────── block_size (multiple of 16, at least 32) ─────────────────────────────►
```

| Element | Role |
|---|---|
| `type_id` | Type of the object, or `KQVM_HEAP_FREE_TYPE_ID` for a free block. |
| `block_size` | Total extent of the block, header and footer included. It is this field, not `payload_size`, that moves a heap walk from one block to the next. |
| `payload_size` | Size requested by the caller: the useful length for the object's semantics. 0 in a free block. |
| `generation`, `mark`, `gc_survived` | Collector state ([11.2](11-garbage-collector.md#112-what-the-collector-reads-in-each-object)). All 0 at allocation. |
| slack | Extra bytes: rounding to 16, or the rest of a free block too small to be split. |
| footer | Copy of `block_size`, written for **every** block, free or live. |

The addresses returned to callers are **payload offsets** in the arena, never C pointers.
`kqvm_heap_header(mem, payload)` finds the header (`payload - 16`). The value 0 means
"failure": no payload can start at offset 0.

A free block keeps its two list links at the start of its payload:

```
 free block
 ┌──────────────────────┬────────────┬─────────────┬───────────┬──────────┬──────────────┐
 │ type_id = 0xFFFFFFFF │ block_size │ 0 … 0       │ next_free │ prev_free│ …   footer   │
 └──────────────────────┴────────────┴─────────────┴───────────┴──────────┴──────────────┘
 0                      4            8             16          20         24
```

## 10.2 Geometry: `KQVM_HEAP_ALIGN` and `KQVM_HEAP_MIN_BLOCK_SIZE`

Block size for a payload of `n` bytes (`kqvm_heap_min_block_size`):

```
need = align16(16 + n + 4)        16 = header, 4 = footer
need = max(need, 32)
```

Examples: `n = 0` gives 32; `n = 12` gives 32; `n = 13` gives 48; `n = 100` gives 128.

**Every block starts at `heap_base + k × 16`** (`KQVM_HEAP_ALIGN`). The alignment is 16 and
not 8 because the header is 16 bytes. With an alignment of 8, for any real block at `H`,
the position `H - 8` would also be a legal header position: each object would have a
"shadow", and marking this shadow would write the `mark` bit into the `block_size` of the
real block. With 16, `H - 8` is never aligned and the alignment test is enough to rule it
out.

**A block is at least 32 bytes** (`KQVM_HEAP_MIN_BLOCK_SIZE`). A free block must hold its
two links (`next_free`, `prev_free`, 4 bytes each): 16 + 8 + 4 rounded to 16 gives 32.
Compaction relies on this minimum ([12.5](12-compaction.md#125-plan-and-move-in-detail)).

## 10.3 The free type: `0xFFFFFFFF`

A free block carries `type_id = KQVM_HEAP_FREE_TYPE_ID` (`0xFFFFFFFF`). Coalescing,
address validation and sweeping read this field alone to know whether a block is free.

> **Why not 0.** `KQVM_TYPE_INT8` is 0. The element buffer of an `array<int8>` is
> allocated with the element's type, hence with `type_id = 0`: it would be taken for a
> free block, and a freed neighbour would absorb it. `0xFFFFFFFF` cannot be the type of
> any object: primitive identifiers do not exceed 255 (`KQVM_TYPE_NONE`), and user types,
> from `0x100` on, fit in 16 bits (the header of an array stores them that way).

## 10.4 Segregated free lists

`mem->free_list_heads[64]` holds the head of each list, or `KQVM_HEAP_FREE_NIL`
(`(size_t)-1`) if it is empty. The links are absolute 32-bit header offsets, with
`0xFFFFFFFF` for "none". Offset 0 is a legitimate header (the first block of a heap that
starts at 0), hence an out-of-band sentinel.

```
 free_list_heads[]
 ┌────┐
 │  0 │──► [block 32] ⇄ [block 32] ⇄ [block 32]
 │  1 │──► NIL
 │  2 │──► [block 48]
 │ …  │
 │ 48 │──► [block 496] ⇄ [block 432]           (409 to 512 bytes)
 │ …  │
 │ 63 │──► [block 20 MiB]                      (beyond 8 MiB)
 └────┘
```

`kqvm_heap_size_class(block_size)` puts a block in the smallest class that can hold it:

| Classes | Block sizes | Width |
|---|---|---|
| 0 – 47 | 32 to 408 bytes | 8 bytes per class: `(block_size - 32) / 8` |
| 48 – 62 | up to 512, 1,024, 2,048… 8 MiB | doubling |
| 63 | beyond 8 MiB | catch-all |

The small classes are fine enough for a list to hold only blocks of the same size: most
objects (short strings, small arrays, instances) fall there. A single list would grow
with the volume allocated, and each allocation would walk it.

## 10.5 Allocation: `kqvm_heap_alloc`

```mermaid
flowchart TB
    S(["kqvm_heap_alloc(mem, type_id, n)"]) --> N["need = block size for n"]
    N --> C["class = kqvm_heap_size_class(need)"]
    C --> L{"a block ≥ need in this<br/>class or a higher one?"}
    L -->|yes| R["remove it from its list"]
    R --> SP{"rest ≥ 32?"}
    SP -->|yes| SPL["split: the rest<br/>becomes a free block"]
    SP -->|no| W["keep the whole block<br/>(the rest becomes slack)"]
    SPL --> Z["write header and footer,<br/>zero the payload"]
    W --> Z
    L -->|no| B{"heap_used + need ≤ heap_size<br/>and slice committed?"}
    B -->|yes| BU["carve the block at<br/>heap_base + heap_used,<br/>heap_used += need"]
    B -->|no| X(["0: heap exhausted"])
    BU --> H["write header and footer<br/>(the memory is already zero)"]
    Z --> G["kqvm_gc_on_alloc"]
    H --> G
    G --> OK(["payload offset"])
```

The search does a first fit in the starting class, then moves to the higher classes: the
first block with `block_size ≥ need` is taken.

**`heap_used` is not the number of live bytes.** It is the high-water mark of what has
already been carved into blocks, live or free, relative to `heap_base`. Only the
extension at the end moves it forward; only compaction moves it back.

**Every allocation returns zeros.** A block taken from a list has its first
`payload_size` bytes zeroed. A block carved at the end does not need to be: the arena is
reserved zeroed (`pal_mem_reserve`) and everything beyond `heap_used` stays zero. The
extension at the end first calls `kqvm_mem_commit_heap`, which commits the heap in 1 MiB
slices ([02 Memory](02-memory.md), no effect under POSIX); a freshly committed slice is
zero too, and a refused commit counts as an exhausted heap. A field no constructor writes
therefore holds 0, never the bytes of a former occupant: a stale address in a new object
would be followed by the tracer and rewritten by compaction.

The allocator never collects. All VM code goes through `kqvm_cpu_heap_alloc`, which
collects and then retries ([11.6](11-garbage-collector.md#116-when-collection-runs-kqvm_cpu_heap_alloc)).

## 10.6 Freeing: `kqvm_heap_free`

Freeing coalesces the block with its free neighbours on both sides, in O(1):

```
            footer of the previous                    header of the next
                   │                                        │
   ┌───────────────▼┬──────────────────────────────┬────────▼──────────────┐
   │ previous   [bs]│ freed block                  │ next                  │
   │ (free?)        │                              │ (free?)               │
   └────────────────┴──────────────────────────────┴───────────────────────┘
     ◄── header_offset - footer                      header_offset + block_size ──►
```

1. `kqvm_gc_on_free` first, while `generation` and `payload_size` are still those of the
   object.
2. **Forward**: the block at `header_offset + block_size`, if it is before
   `heap_base + heap_used` and free, is removed from its list and absorbed.
3. **Backward**: the footer read just before the header gives the size of the previous
   block; if it is free, it is removed from its list and the merged block starts at it.
4. The result becomes a free block (free `type_id`, collector fields at 0, footer
   rewritten) placed at the head of the list of its new class.

The payload is not cleared (only the 8 bytes of the links are written): it will be at the
next allocation of the block. `kqvm_heap_add_free_block` creates a free block **without**
coalescing; compaction uses it to rebuild the lists, where each gap is bordered by live
blocks.

`kqvm_heap_free` does not check its argument. It has only two callers: sweeping
([11.5](11-garbage-collector.md#115-sweeping)), and the `map` natives (`map_natives.c`), which
free the buckets a growth replaces and the entries they remove. No instruction frees an
object.

## 10.7 Growing in place: `kqvm_heap_try_grow`

`kqvm_heap_try_grow(mem, payload, new_size)` grows a live block without changing its
address:

| Situation | Effect |
|---|---|
| The block already has enough slack | `payload_size` takes the new value, the bytes gained are zeroed, returns 1 |
| The next neighbour is free and the sum is enough | the neighbour is absorbed (split if the rest is at least 32), footer rewritten, bytes gained zeroed, `kqvm_gc_on_grow`, returns 1 |
| No free neighbour, or too small | nothing changes, returns 0: the caller must allocate elsewhere and copy |

The zeroing is necessary: the absorbed extent contains the block's old footer, and the
neighbour's header and links. No opcode or native calls it: the growth of an array
allocates a new buffer ([7.5](07-strings-and-arrays.md#75-growth)). The unit tests of
`tests/test_value.c` exercise it.

## 10.8 Validating an address: `kqvm_heap_resolve_object_type`

Two functions answer "which object starts at this address?". They do not serve the same
callers.

| Function | For whom | What it does | Cost |
|---|---|---|---|
| `kqvm_heap_object_type_at` | the holder of a **typed reference**: the collector's marker, the base of an interior pointer | bounds, alignment, reading of the header, refusal of a free block or of a zero size | O(1) |
| `kqvm_heap_resolve_object_type` | the holder of a **word nobody vouches for**: the debugger, reflection and the type test on a bare `address`, the conservative fallback of the stack walk | **exact** answer: an allocated block starts there, or nothing | O(number of blocks) in the shipped VM |

A typed reference is an object start by construction
([11.4](11-garbage-collector.md#114-marking)): reading its header is enough. An arbitrary word
is not, and a header and a footer that agree prove nothing: the **data** of an object can
read that way.

```
 array<int32> where three consecutive elements hold 12:

              ┌──────┬──────┬──────┐
   …          │  12  │  12  │  12  │   …
              └──────┴──────┴──────┘
          ▲      ▲      ▲      ▲
          │      │      │      └─ "mark" at +13: a byte of this value
          │      │      └─ "footer" read at +8 (block_size - 4): 12, it agrees
          │      └─ "block_size" read here, at +4: 12
          └─ assumed header, 4 bytes before the first 12
```

Marking such an address would write `mark = 1` into the third value: 12 would become 268.
A value wrongly retained only costs one cycle; a write into the data of a live object
corrupts the program. Hence the exact answer:

```mermaid
flowchart LR
    A["addr"] --> R{"header = addr - 16<br/>in [heap_base, heap_base + heap_used)?"}
    R -->|no| N([0])
    R -->|yes| AL{"aligned on 16<br/>from heap_base?"}
    AL -->|no| N
    AL -->|yes| B{"does a block start<br/>exactly there?"}
    B -->|no| N
    B -->|yes| G{"type not free, block_size<br/>inside the heap, footer = block_size?"}
    G -->|no| N
    G -->|yes| Y(["1, type_id"])
```

"A block starts exactly there" is decided in two ways:

- **in the shipped VM**, by `kqvm_heap_find_object_type_slow`: a walk of the blocks from
  `heap_base`, `block_size` by `block_size`, which succeeds if it lands exactly on the
  header and fails if it goes past it;
- **in an `KQVM_HEAP_VALIDATE` build**, by the **object-start table**
  (`mem->block_starts`): one bit per 16-byte slice of the heap, the grid on which every
  block starts. The bit is set at allocation (`kqvm_heap_start_set`), cleared at freeing
  (`kqvm_heap_start_clear`), and the whole table is rewritten by compaction. It costs
  1/128 of the heap, in a reservation separate from the arena. Without
  `KQVM_HEAP_VALIDATE`, these three functions do nothing and the table does not exist.

The checks that follow (type, size, footer) decide nothing on a sound heap; they guard
against a corrupted heap. The alignment is tested **before** reading the header: reading
an `kqvm_obj_header_t` at a misaligned address is undefined behaviour.

An address **interior** to an object has no resolution: it carries the `INTERIOR` tag
([03 Types](03-types-and-rtti.md)) and its owner holds the object: the slot that holds the
array from which `itemaddr` took the element ([11.4](11-garbage-collector.md#114-marking)).

## 10.9 Diagnostics: `KQVM_HEAP_VALIDATE`

Compiled only with `-DKQVM_HEAP_VALIDATE`, that is, in `bin/kqvm_asan_compactstress` and in
the tests `bin/test_vm_gc_asan` and `bin/test_vm_objects_asan`. They name an allocator
corruption at the moment it happens, instead of a SIGSEGV much later in the sweep.

| Check | What it verifies | Called |
|---|---|---|
| `kqvm_heap_validate` | linear walk: plausible sizes, alignment, footer = `block_size`, object-start bit set for a live block and for it alone (neither a free block nor the inside of a block); then each list: bounds, alignment, free type, right class, consistent `prev_free` links, no cycle | before sweeping and after each freeing it does (`gc.c`), after MOVE (`compact.c`) |
| in `kqvm_gc_try_mark_header` | the typed reference the marker follows is an object start according to the table; otherwise the marker has read data as a header: the message names what it was following (register, stack value, field, global) and the VM stops (`abort`) | at each marking |
| in `kqvm_vm_walk_frame` (`cpu.c`) | a frame slot tagged with a string or a reference, whose value falls in the heap, designates an object start; otherwise the message names the slot, the function, the word and the local that lives in this slot, and the VM stops | at each stack walk |
| `kqvm_heap_check_payload` | the object is not already free, its footer is right, and it is indeed a **block start** reached by the walk (otherwise it was swallowed by a neighbouring free block) | on each object before its freeing by the sweep |
| in `kqvm_heap_free_list_remove` | the block removed is indeed in the list of its class | at each removal |

`kqvm_heap_check_payload` catches what `kqvm_heap_validate` does not see: a swallowed block
leaves a heap that walks without error; it simply no longer appears in it.

## 10.10 Invariants to preserve

- **The footer is written for every block**, at each allocation, split, freeing and
  growth. Backward coalescing and address validation depend on it.
- **No object type is `0xFFFFFFFF`**, and no free block carries another type.
- **Every block starts at a multiple of 16 from `heap_base` and is at least 32 bytes.**
  Compaction reproduces these rules with the same constants.
- **Never mark an untyped word on the strength of its header.** Only
  `kqvm_heap_resolve_object_type` answers for a word nobody vouches for;
  `kqvm_heap_object_type_at` is reserved for typed references, because data can read as a
  header.
- **The object-start bit follows the block** (`KQVM_HEAP_VALIDATE` builds): set when a
  block becomes live, cleared when it is freed, never elsewhere. Any code that creates,
  moves or deletes a live block without going through `kqvm_heap_alloc` /
  `kqvm_heap_free` keeps the table up to date, as compaction does.
- **Beyond `heap_base + heap_used`, the memory is zero.** Any code that moves `heap_used`
  back must zero the end.
- **Every allocation returns a zeroed payload**, whether it comes from a list, from the
  extension at the end or from `kqvm_heap_try_grow`.
- **GC accounting goes through the allocator alone**: `kqvm_gc_on_alloc`,
  `kqvm_gc_on_free` (before any write into the header), `kqvm_gc_on_grow`.
- **A block is removed from its list before its `block_size` changes**: the class is
  recomputed from this field.

## 10.11 Testing the allocator

| Test | What it covers |
|---|---|
| `tests/test_value.c` | extension at the end, exact reuse, forward and backward coalescing, split, `kqvm_heap_try_grow`, GC accounting |
| `bin/kqvm_asan_compactstress` | heap validated continuously under ASan, with frequent collection and compaction ([12.9](12-compaction.md#129-testing-and-measuring)) |
| `bin/test_vm_gc_asan`, `bin/test_vm_objects_asan` | programs written in C on the VM, under ASan, GC and compaction stress, heap validated ([11.9](11-garbage-collector.md#119-testing-the-collector)) |
