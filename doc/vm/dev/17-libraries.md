# 17. Dynamic libraries and reflection

> **In short.** A program can load a `.kqd` library at run time: Koloq code compiled
> separately, with its globals and its types. To the VM, a loaded library is a **module**:
> it has an id, its own function table, its field table, its globals and its imports,
> exactly like the program (module 0). Its globals go in a region of the arena shared by
> all actors, its types enter the program's table, and its functions are reached through
> function references that carry the module id. The dependencies of an executable are
> loaded before `main`; `lang.dynlib` loads others during execution; `lang.reflect` calls
> Koloq code by name from a native.

| | |
|---|---|
| **Code** | `include/kqvm/dynlib.h`; `src/core/dynlib.c` (search, allowlist, region size); `src/core/dynlib_load.c` (header, tables, region, registry, type import, imports, relocations); `src/core/program.c` (`kqvm_dynlib_load_program`: words, functions, fields, K[] of a library; `kqvm_program_bind_imports`: imports of the executable); `src/main.c` (`kqvm_bind_libraries`); `src/core/runtime.c` (`kqvm_cpu_dynlib_open`, `kqvm_cpu_dynlib_close`); `src/core/cpu.c` (`kqvm_vm_resolve_fnref`, `kqvm_vm_find_fn`, `kqvm_vm_nested_call`, `callx`); `src/native/dynlib_natives.c`, `src/native/reflect_natives.c` |
| **Prerequisites** | [02 Memory](02-memory.md), [03 Types and RTTI](03-types-and-rtti.md), [04 Loading](04-loading.md), [06 Calls](06-calls.md), [08 Classes](08-classes.md), [13 Natives](13-natives.md) |

The format is described by `koloq/doc/format/kqd.md`. The reader is authoritative: an
export entry is 20 bytes, the length of a string of the string pool 4 bytes.

---

## 17.1 What a `.kqd` is, seen from the VM

A `.kqd` is **self-contained** as far as the standard library goes: the static modules it
imports are linked into it. It can import **functions** from other dynamic libraries (its
import table, its dependency table). Its exports name its functions by their **index** in
its function table, its data by their offset in its globals block.

| Section | What the VM does with it |
|---|---|
| header | `KQDL`, major version 2, little-endian, ABI identity (string index at `0x84`), offsets bounded by the file size (`dl_parse_header`) |
| TEXT | 32-bit words read into the library's program (`kqvm_dynlib_load_program`, pass 0), like the TEXT of a `.kqx` ([04](04-loading.md)) |
| RTTI | read by the same parser as that of a `.kqx`: types, globals (at their placed addresses), function table with their K[] and their `try`, field table |
| DATA, POOL, BSS, GOT | placed in the `.kqd` region of the arena (17.3); the GOT receives the resolved address of each import, though nothing reads it back |
| PLT | ignored |
| exports, imports, relocations, dependencies | tables of `kqvm_dynlib_t` (`dl_parse_*`) |
| metadata | interfaces the library was compiled against, checked at loading (17.5) |
| DEBUG | kept (`lib->debug`) for the lines of stack traces |

```mermaid
flowchart LR
    F[(".kqd file")]
    subgraph H ["host memory: kqvm_dynlib_t"]
        PR["prog: kqvm_program_t<br/>words, functions, fields, K[], imports"]
        R["exports, imports, relocations,<br/>dependencies, debug"]
    end
    subgraph A ["program arena, below heap_base"]
        B["DATA | POOL | BSS | GOT block<br/>in the .kqd region"]
    end
    P["program RTTI table"]
    F --> PR
    F --> R
    F --> B
    PR -->|"type import"| P
```

`lib->prog` is a complete `kqvm_program_t` ([04](04-loading.md)) whose `prog.id` is the
library id and `prog.dynlibs` the registry. Every `kqvm_fn_t` of the library has this
`kqvm_prog_t` as its `module`: so the VM knows, at each call and each return, which module
it executes in ([06](06-calls.md)). `lib->rtti` shares the table of this program
(`rtti_shared`).

## 17.2 Search path

`kqvm_dynlib_find` appends `.kqd` to the name if it does not carry it. An absolute name is
looked for only where it is; otherwise each directory is tried in order and the first
existing `<dir>/<name>` wins (a path that is too long is refused, never truncated).

The list starts as `.`, `./lib`, `/usr/lib/koloq`, `/usr/local/lib/koloq`. Each configured
directory is **added at the front** if it is not already there: `-l A -l B` searches B, A,
then the starting list. The configured directories come from `kqvm -l DIR` /
`--lib-dir DIR` (repeatable, 256 at most), otherwise from `KOLOQ_LIB_DIR` (separated by the
platform's list separator, `:` on POSIX; empty entries ignored), otherwise `./lib`.
`kqvm_dynlib_configure` sets the list at startup, before any actor: it has no lock.

## 17.3 The `.kqd` region in the arena

A library's globals are shared by all actors, whereas every address above `heap_base`
belongs to **one** actor ([02](02-memory.md)). The `.kqx` loader therefore reserves a
region between BSS and the heap:

```
 0                                                              heap_base
 ┌──────┬──────┬──────┬──────────────────────────────────────────┬─────────┬───────
 │ DATA │ POOL │ BSS  │ .kqd region (dynlib_base, dynlib_size)   │ heap    │ stack
 └──────┴──────┴──────┴──────────────────────────────────────────┴─────────┴───────
                      ┌──────────────────────────────┬──────┐
                      │ lib 1: DATA|POOL|BSS|GOT     │ free │   blocks aligned on 16,
                      └──────────────────────────────┴──────┘   first-fit
 └─────────── shared: kqvm_globals_t.total_size = heap_base ───────┘
```

A library global is a global like any other: below `heap_base`, shared, read by
`kqvm_mem_ptr` with no special case.

| Setting | Value |
|---|---|
| Default size | `KQVM_DYNLIB_DEFAULT_REGION_SIZE`: 1 MiB (0 if `KQVM_ENABLE_DYNLIB=0`) |
| Command line | `kqvm --dynlib-size SIZE`; 0 accepted |
| Exhaustion | `KQVM_DYNLIB_ERR_REGION_FULL`, a message that names the option |

`kqvm_load_kqx_bytes` reserves the region of `kqvm_dynlib_region_size()` bytes for every
program, and then creates the registry (`kqvm_dynlib_registry_init`, then
`kqvm_dynlib_registry_attach_program` on the program's RTTI table). A region of size 0
creates no registry (`cpu->dynlibs == NULL`): `kqvm_cpu_dynlib_open` then returns "not
found", `lang.dynlib.load` returns -1, and an executable that has dependencies stops before
`main`.

The region allocator (`dl_region_alloc`, `dl_region_free`) keeps a list of free ranges
sorted by address. An allocation takes the first range that is large enough; a release
reinserts the range and merges it with its neighbours. A block is **zeroed** before DATA,
POOL and GOT are copied: a reused range still holds the bytes of the previous library, and
BSS must start at zero.

## 17.4 Modules and function references

The program is module 0. Each loaded library receives an id (`next_id`, starting at 1)
which is also its module id. A function is designated as a **value** by a function
reference ([6.9](06-calls.md#69-function-references-and-modules)):

```
 KQVM_FNREF(module, index)

 bit 63   62   61   60   59 ──────────── 32   31 ──────────────── 0
      ┌───┬───┬───┬───┬──────────────────────┬──────────────────────┐
      │ 0 │ 0 │ 0 │ 1 │ module id            │ index in ITS table   │
      └───┴───┴───┴───┴──────────────────────┴──────────────────────┘
```

| Who produces a reference | How |
|---|---|
| `loadfn` | `KQVM_FNREF(id of the current module, Bx)` |
| a K[] constant of function type in the executable | `kqvm_program_function_refs` at loading |
| a K[] constant of a library | `TEXT_BASE_OFFSET` relocation (17.6) |
| a function export | `kqvm_dynlib_export_address`: `KQVM_FNREF(id, index)` |
| a resolved import | the address of the export it designates |

`kqvm_vm_resolve_fnref` resolves it: module 0, the program's table; another id,
`kqvm_dynlib_by_id` then `lib->prog`. An unknown id or an index outside the table gives
`NULL`, and `callr` faults; the value 0 is the null function, on which `callr` raises
`NullPointerException`. **An id is never reused**: a reference that survives the unloading
of its library leads to a fault, never to the library loaded next.

The other high bits have other uses: bit 63 marks a vtable slot in the method id of an
actor message (`KQVM_METHOD_SLOT_BIT`, [15](15-actors.md)); bit 62
(`KQVM_CODE_ADDR(id, word)`) marks, in a stack trace entry, a word of a library, so that
printing the trace finds its DEBUG section (6.10).

**Operands are relative to the module.** `callk`, `callb`, `loadfn`, the field index of
`getf`/`setf` and the global index of `loadg`/`storeg`/`leag` count in the tables of the
module of the executing function (`mod = kqvm_vm_module_of(vm, fn)`, updated at each call
and each return). A library global is therefore read in the library's globals table, at
the address where its block was placed.

**Calling a function of another module**:

| Route | Instruction |
|---|---|
| an imported function, bound at loading | `callx A, Bx`: entry `Bx` of the current module's import table (`mod->imports`); a `NULL` entry (unresolved weak import) faults |
| a received function value | `callr` on a reference of any module |
| a virtual method | `callm`: a class's vtable is built by looking for `Class@method` in the program, then in each loaded library, in loading order (`kqvm_vm_find_fn`) |
| C code | `kqvm_vm_nested_call` on a reference (17.10) |

## 17.5 Loading: `kqvm_dynlib_load`

```mermaid
flowchart TB
    A{"name allowed?"} -->|no| D([ERR_DENIED])
    A -->|yes| B{"already loaded<br/>under this name?"}
    B -->|yes| RC(["ref_count + 1"])
    B -->|no| F["search (17.2), read"]
    F --> ID["id taken here"]
    ID --> H["header and tables,<br/>bounded by the file size"]
    H --> ABI{"ABI identity = kqvm_abi_identity()?"}
    ABI -->|no| BA([ERR_BAD_ABI])
    ABI -->|yes| DEP["dependencies: REQUIRED not found<br/>or refused = failure"]
    DEP --> IF{"interfaces compatible?"}
    IF -->|no| BI([ERR_INTERFACE])
    IF -->|yes| PL["block in the region, zeroed then filled"]
    PL --> P0["pass 0: words and RTTI section<br/>(kqvm_dynlib_load_program)"]
    P0 --> TY["type import (17.7)"]
    TY --> IM["imports: own export, then named library,<br/>then all; STRONG not found = failure"]
    IM --> RL["DATA relocations (17.6)"]
    RL --> P1["pass 1: types translated, imports bound,<br/>K[] relocations, slot counts"]
    P1 --> GOT["GOT filled"]
    GOT --> OK([added to the registry])
```

- **The allowlist comes before everything**, even before sharing by name:
  `KOLOQ_DYNLIB_ALLOWLIST` if set and not empty, otherwise `--dynlib-allow`; exact names
  separated by commas. Absent: everything is allowed. Made only of commas and blanks: it
  refuses everything.
- **The id is taken before the header**: a malformed file consumes one, and a library has
  a smaller id than its dependencies.
- **ABI identity.** The header names the toolchain version that produced it; any identity
  other than `kqvm_abi_identity()` is refused, with both identities in `error_detail`.
- **Dependencies.** A dependency already loaded is skipped. An `OPTIONAL` dependency that
  is not found or is refused is ignored; any other loading error of a dependency makes the
  library fail. A dependency is added to the registry before the library that asks for it.
- **Interfaces** (`dl_check_interfaces`), before any placement: what the library was
  compiled against is compared with the metadata of the libraries already loaded and of
  the program, in both directions. A difference makes the loading fail
  (`KQVM_DYNLIB_ERR_INTERFACE`), with the declaration at fault in `error_detail`.
- **Pass 0** (`kqvm_dynlib_load_program`, through the pointer `kqvm_dynlib_load_hook`): TEXT
  must be a multiple of 4 bytes; the RTTI section is read by `kqvm_parse_rtti` with the
  DATA, POOL and BSS addresses of the placed block, then frozen.
- **Pass 1**, once the types are imported (same function, `phase = 1`): the types of
  returns, locals, `try` clauses and of the field table are translated into program ids
  (`kqvm_dynlib_map_type`); the module's import table is filled (17.6); the K[] relocations
  are applied; then `kqvm_program_slot_counts` computes, **with the program's RTTI table**,
  the slot count of the parameters and of the composite result of each function
  ([06](06-calls.md)). A type unknown to the program's table makes the loading fail.
- A failure after placement releases everything: types (`dl_release_types`), block, host
  memory.

The loader does not run the initialization: `kqvm_cpu_dynlib_open` does (17.8).

## 17.6 Relocations and imports

The linker emits relocations in only two sections. Any other section, or another kind in
one of them, makes the loading fail (`KQVM_DYNLIB_ERR_UNSUPPORTED`) rather than being
ignored.

| Section | Kind | Effect |
|---|---|---|
| `DATA` (1) | `DATA_BASE_OFFSET` (8) | the 8 bytes at `offset` in DATA receive `data_address` + stored value + addend (`dl_apply_relocations`) |
| `KPOOL` (4) | `TYPE_ID` (7) | entry `addend` of the K[] of function `offset`: a type id of the library, replaced by the program's |
| `KPOOL` (4) | `TEXT_BASE_OFFSET` (6) | the same entry becomes a function reference tagged `ADDRESS`: the resolved import `symbol_idx` if `symbol_idx < import_count`, otherwise `KQVM_FNREF(id, stored value)`, a function of the library itself |

**`DATA_BASE_OFFSET`.** The linker links a library with a data base of 0: a pool string
written into an initialized global is stored as its offset in the DATA | POOL | BSS block.
This relocation adds the address where the block is placed. A reference that kept its raw
offset would read or write the **program's** global located at the same address.

TEXT holds only indices (functions, fields, globals, constants): no relocation touches it.

**Imports of a library.** `dl_resolve_imports` resolves each import: an export of the
library itself, otherwise a public export of the library named by the import, otherwise of
any loaded library. A `STRONG` import not found makes the loading fail
(`KQVM_DYNLIB_ERR_SYMBOL`); a `WEAK` import stays at 0. In pass 1, only **function** imports
are accepted: each becomes a `const kqvm_fn_t*` of the module's import table
(`prog.imports`), the one `callx` calls.

**Imports of the executable.** An executable carries, at the end of its RTTI section, an
`IMPT` block: its dependencies, the functions it imports and the K[] entries that hold a
reference to one ([04](04-loading.md)). `src/main.c` (`kqvm_bind_libraries`), once the VM is
set up, loads each dependency through `kqvm_cpu_dynlib_open` (its initialization then runs),
then `kqvm_program_bind_imports` resolves each symbol among the public **function** exports
of the loaded libraries, fills the program's import table and writes the references into
the K[]. A symbol that no library exports stops the program before `main`:
`kqvm: <prog>: the function '<symbol>' is exported by no library loaded`. A dependency that
does not load reports itself as `kqvm: dl_open '<name>.kqd': <reason>`.

## 17.7 Type identity

A library's types are numbered in **its** registry, starting at 256 like those of the
program. `dl_import_types` brings them all into the program's table:

| Library type | Program id |
|---|---|
| named, and the program has a type of the same name and same kind | the program's (exported types, stdlib types) |
| `external` (named placeholder) | the program's type of the same name, otherwise that of an already loaded library, otherwise a new empty entry |
| any other, including a synthetic name (containing `#`, for example `array#3`) | a **new** id, the type copied with each id and name translated |

```
 library registry                       program table
 256  Point      (named, known)   ──►   261  Point           (the program's type)
 257  array#3    (synthetic)      ──►   900  translated copy ┐ free entries after the
 258  Helper     (unknown)        ──►   901  translated copy ┘ program's last type
 type_map = [261, 900, 901]             [type_lo, type_hi) = [900 − 256, 902 − 256)
```

**A class or a struct taken by its name must have the layout of the table's type**
(`dl_same_instance_layout`, after all the matches). Its fields are compared (name and type,
in order), its virtual methods in order (by name, signature key included: the slot of a
virtual call is fixed at the link of each unit, as an immediate in `callm`), and its
parents the same way, along the whole chain (`dl_same_chain`). A generic instance also
compares all its methods. A difference refuses the loading (`the type T has another layout
than the one already loaded`, followed by `(its parent P)` when a parent differs). Two
`.kqd` each linked with their own copy of a static library in two versions run into this
check (test `vm/dynlib_class_versions_layout`). Non-virtual methods are not compared: each
unit reaches its own through its symbol.

**A module linked statically into several units has a single state**
(`dl_share_module_globals`): a library takes the globals of the first unit that has the
module (the program, then the libraries in loading order), its `__initialized__<module>`
flag included. If that unit has a global of the module **with the same name and another
type**, it is another version of the module: the loading is refused (`the global cfg_level
of the module cfg has another type than in plug1.kqd: another version of the module`, test
`vm/dynlib_module_global_versions`). A global that the other unit does not have (the linker
removed it from the program) leaves the library its own copy. Together with the type check,
this is rule 14.3.6: a program carries a single version of each library its parts share
(test `vm/dynlib_contract_versions`).

`type_map[i]` gives the program id of type `i + 256` (`kqvm_dynlib_map_type`). The
library's globals are retyped during the import; its functions, its fields and its K[] in
pass 1 (17.5). From then on, the VM asks all its type questions to the program's table
(`cpu->rtti`), whatever module executes; function names are read in the module's table
(`module->rtti`), including the `method` that `onBeforeMessage` and `onAfterMessage`
receive (the actor's `msg_fn_names`). `kqvm_dynlib_type_by_name`
(`lang.dynlib.type_by_name`) is a plain lookup.

**The program's table is never reallocated**: actors read it without a lock. New types go
into the free entries after the program's last type, up to the fixed capacity (2^20 entries
by default, `kqvm --type-table N` for fewer, 4,096 at least) -- or into a range an unloaded
library left and the census freed (17.12) --, otherwise `KQVM_DYNLIB_ERR_TYPES_FULL`. On a
full table, `kqvm_cpu_dynlib_open` first runs two release cycles of the frozen region, each
ended by its own full collection when no other CPU is alive, and tries the load once more. The table costs only the entries its types write: its pages
are taken on write, and its scans stop at the last written entry (`used`). Their names are
served by an extension of the string pool (`string_ext`); a name identical to a string of
the program reuses its index, so that method names compare between a program class and a
library subclass. Per-type facts are served only below `facts_count`, raised only after
`kqvm_rtti_compute_facts_range`.

## 17.8 Opening, initialization, closing

`kqvm_cpu_dynlib_open(cpu, name, &id, &status)` (`runtime.c`) is the only opening path:
dependencies of an executable (`kqvm_bind_libraries`) and `lang.dynlib.load`.

1. Under the registry lock: `kqvm_dynlib_load`.
2. Outside the lock, for **each** library of the registry not yet initialized, in registry
   order (dependencies before the library that asks for them): its `__init__` function
   runs once. The header gives its index plus one (`init_offset`, 0: none); the VM calls it
   through `kqvm_nested_call_hook` on `KQVM_FNREF(id, init_offset - 1)` (17.10).
   `initialized` is set before the call.
3. An initialization that faults returns 0: `cpu->status` says so, and the caller stops.

```mermaid
sequenceDiagram
    participant M as main.c / native dynlib.load
    participant C as kqvm_cpu_dynlib_open
    participant R as registry (lock)
    participant V as VM: nested call
    M->>C: name
    C->>R: kqvm_dynlib_load (dependencies first)
    R-->>C: id
    loop each uninitialized library
        C->>V: __init__ (KQVM_FNREF)
        V-->>C: return on the sentinel
    end
    C-->>M: id, status
```

`kqvm_cpu_dynlib_close(cpu, id, &result)` drops a reference; at the last one, it resets
`initialized` to 0 and unloads (17.12). The finalization function the header can name
(`fini_offset`) is read but no path runs it.

**Shared registry.** One `kqvm_dynlib_registry_t` per program, shared by all CPUs
(`cpu->dynlibs`, passed to each actor, `prog.dynlibs` on the VM side). Its mutex serializes
loads, unloads and lookups.

**GC and traces.** The globals of loaded libraries are roots, already typed with program
ids (`kqvm_gc_scan_globals`, and compaction likewise). A frame of a library, in an
exception's trace, carries the name read in its module's table and words labelled
`KQVM_CODE_ADDR(id, word)` to find the line in its DEBUG section (`kqvm_vm_frames_at`,
[6.10](06-calls.md#610-the-call-stack-of-a-trace)).

## 17.9 `lang.dynlib` natives

`0x1201`–`0x1208`: a facade. `load` and `unload` go through `kqvm_cpu_dynlib_open` /
`kqvm_cpu_dynlib_close`. **A native never raises**: it returns -1, `UINT64_MAX`, `""` or
`false`, and `dynlib.kq` raises `DynLibException` (details in
[chapter 14](14-native-catalogue.md)). Two rules:

- **Copy out of the registry, then allocate.** An allocation can collect, and the
  collection takes the registry lock to scan the libraries' globals.
- **Publish before filling.** `exports` writes the zeroed array of `Export` into the reply
  slot **before** the loop that allocates twice per entry.

## 17.10 Reentrant call and `lang.reflect`

Two hooks that the VM sets up at initialization (`kqvm_vm_init_common`) serve every call of
Koloq code from C: `kqvm_nested_find_hook` (`kqvm_vm_nested_find`: a function by its symbol,
`Class@method` or free name, in the program then in each library; its reference, the types
of its parameters and of its result) and `kqvm_nested_call_hook` (`kqvm_vm_nested_call`).
They serve `reflect`, FFI callbacks and library initialization.

**`kqvm_vm_nested_call`** runs a function to completion, inside the native that asks for
it, on the slot stack of the current VM:

```
 vm->base ─►  ┌──────────────────────────────┐  frame of the native's caller
              │ …  (frame_size slots)        │
 top      ─►  ├──────────────────────────────┤  result slot (empty)
 base     ─►  │ self (ADDRESS), if a method  │  callee window, zeroed
              │ arguments: scalars, or       │  over frame_size slots
              │ tag + composite payload      │
              └──────────────────────────────┘
 callinfo: ret_pc = sentinel, base = vm->base, ret_slot = top - vm->base
```

Then `kqvm_vm_run` runs until a return reaches the sentinel word (`message_done`).
`cpu->nested_call_depth` is raised during the execution. Afterwards `base`, `fn`, `pc`,
`depth`, `message_done`, `native_sp` and `rest_sp` are restored. A composite result is
copied into a heap block and returned by its address; any other is returned as is.

**The caller's frames stay roots**: the callee window is placed above the current frame
and the `callinfo` entry keeps the caller's base; the root scan
([11](11-garbage-collector.md)) sees all frames, on both sides of the nested call.

**An exception does not cross the native.** The handler search (`kqvm_vm_raise`) stops at
the entry whose return is the sentinel: the exception is uncaught **for this call**, the
CPU goes into fault and the call returns 0. The native then fails; `calln` finds the CPU in
fault with an uncaught exception and re-raises it in the `try` blocks of its own caller
(`kqvm_vm_reraise_uncaught`). An FFI callback, for its part, puts the CPU back to running
and returns 0 to the C code that called it.

**`lang.reflect` natives** (16 ids in `0x1501`–`0x1511`):

- **Resolution by name and argument count**, never by type. A method is looked up by
  demangled name in the class, then in **each** of its parents, in declaration order,
  recursively, with `self` shifted to the parent's sub-part; a private or protected member
  is invisible. Its function: `kqvm_nested_find_hook` on `Class@method`. `call` only targets
  the exported functions of a library.
- **Not found**: an `Any` whose `_addr` is `UINT64_MAX`; `reflect.kq` raises
  `ReflectException`.
- **`box`**: a string or a reference by its own address, with its **actual** class
  (header); a primitive or an enum by a copy in the heap; a composite by a copy in the
  heap. An `address` that is exactly the start of a live instance becomes that instance.
- **Arguments**: read from their box at the type of the **parameter**, taken from the
  function's locals (`param_types` of `kqvm_nested_target_t`).

> **Trap.** An address held only in a C variable is invisible to the GC. Before each
> allocation that could collect it, `reflect` writes it into its reply slot under the
> `objref` tag: that is a tagged slot of the natives stack, hence a root.

**`Any._addr` is traced by the GC**, although it is of type `uint64`. When the RTTI is
frozen, the VM records the class and the offset (`reflect_any_class`,
`reflect_any_addr_offset`). The tracer marks the object if the value is exactly the start
of a live object; compaction rewrites it as a precise slot
([12.4](12-compaction.md#124-heap-slots-precise-or-ambiguous)).

## 17.11 Actor wait inside a nested call

On a worker, a wait normally suspends the actor to free the thread ([15](15-actors.md)). A
suspension cannot cross a nested call: the native still has its C frames on the stack. Each
CPU counts its nested executions (`nested_call_depth`, raised by `kqvm_vm_nested_call`), and
a single rule decides:

```c
kqvm_cpu_waits_in_place(cpu) = cpu->self_actor == NULL || cpu->nested_call_depth > 0
```

When true, every wait blocks the thread in place: `acallw`, `fwait`, `all_responses` /
`first_response` with or without a timeout, blocking natives (`kqvm_cpu_blocking_start`).

```mermaid
sequenceDiagram
    participant W as Worker (actor A)
    participant N as reflect.invoke
    participant M as Koloq method
    participant B as actor B
    W->>N: calln
    N->>M: kqvm_vm_nested_call (depth 1)
    M->>B: acallw
    Note over M,W: waits_in_place: the worker blocks here
    B-->>M: reply
    M-->>N: ret to the sentinel
    N-->>W: Any (depth 0)
```

A pool of **a single** worker would deadlock if the target had to go through that worker;
by default there are as many workers as cores. Compaction refuses to run while
`nested_call_depth > 0` ([12.6](12-compaction.md#126-when-compaction-runs)).

## 17.12 Unloading and reloading

```mermaid
stateDiagram-v2
    [*] --> Loaded: load (new typeset)
    Loaded --> Loaded: load of the same name (ref_count + 1)
    Loaded --> Retired: unload at ref_count 0<br/>(types retired,<br/>unload_generation + 1)
    Retired --> Loaded: same file, same numbers<br/>of types and strings (range reused)
    Retired --> Loaded: file changed (new range)
    Retired --> Freed: a release cycle that began after<br/>the unload found no value of its types<br/>(entries emptied, range free)
    Freed --> [*]: a later load takes the range
```

`kqvm_dynlib_unload` removes the library from the registry, marks its types `retired`,
increments `unload_generation`, returns its block to the region and frees its program
(`free_program`): its functions, its K[] and its tables are freed.

**Types leave the table once no value carries them.** The registry keeps, per file path,
the types created (`kqvm_dynlib_typeset_t`). At unloading they are marked `retired`:
`kqvm_rtti_find_type_by_name` skips them. When the same file is reloaded while its range is
still there, the same range is reused: a load / unload loop consumes its ids only once.

An unloaded library's range waits for a **census** (`retired_epoch`, the epoch of the frozen
region's release when it was unloaded; the unload asks a release cycle). The release cycle of
the frozen region (frozen.h) already makes every CPU alive run a full collection of a new
epoch; each type entry keeps the last epoch that reached it (`census`, rtti.h) and how many
values in transit hold it (`held`):

- a full mark notes the type of every object it marks and of every typed value (a composite
  in place, by its slot's tag) (`kqvm_gc_try_mark_header`, `kqvm_gc_mark_value`);
- a deep copy into a heap notes the types it makes (a message opened, a reply, `clone`, an
  actor's copy of a global): a copy made after its source's heap reported, into a heap that
  already had, is seen this way;
- a transfer (a message's argument, a reply, in a transit heap no marker walks) holds the
  types of its objects until it is freed; the copy into it notes nothing;
- a frozen block lists the imported types of its value at the freeze, noted when a cycle
  keeps the block.

When a cycle ends (`census_done`), `kqvm_dynlib_reclaim_types` -- run by the next load that
needs a fresh range -- frees a range retired before it if none of its entries was reached in
it, held, or taken up again by a load, and if no entry that stays names one of its types (a
parent, a field, an element, a case and its boxed pointer, a method's signature, a function
signature's type: a closure over the kept entries). Its entries are emptied -- kind NONE,
still `retired`, every search skips them -- their `generation` raised, the function
signatures they own dropped, `unload_generation` incremented; the range goes to `free_types`,
where a later load takes it (first fit) before `type_next`. The typeset keeps its strings (a
program type's written name may be one of them) but no path: a reload of the file makes a new
one. A range taken again lies below `facts_count`: its facts are computed with `facts_count`
lowered to it meanwhile, so that no getter reads the old ones. The range of a library whose
shared types (the standard library's, function types) later loads take up stays as long as
one uses them. The region is there by default (`kqvm --frozen-size`, 64 MiB): the census runs
in every program; without one (`--frozen-size 0`) there is no cycle and nothing is
freed. A cycle ends only once every CPU alive reported a full collection: an actor busy in
a long handler delays it, and the reclaim with it (a load that finds the table full then fails as
before, and a later one succeeds). What a freed range leaves -- its strings, its entries in the
index by name, the extension of the string pool -- stays: about 24 KB per library of fifty
classes (3,000 distinct libraries loaded and unloaded in `--type-table 8192`, peak RSS 4.7 MB
with one, 76 MB with 3,000). Test `vm/dynlib_type_ranges_freed`: thirty libraries of sixty
classes fit in 4,096 entries, twenty-eight of them filled it otherwise; an actor alive of an
unloaded class, and an object in a message waiting in a busy actor's mailbox, keep theirs.

**Another library takes up the retired entries it shares.** The import's lookups
(`dl_loaded_type_named_kind`, `dl_loaded_instance_named`, `dl_table_type_like`, tuples,
variants, map aliases) take a live entry first, otherwise a retired entry of the same
identity (`DL_PREFER_LIVE`): a standard library type, a function type, an array that an
unloaded library had brought in are not recreated at each loading of another library. A
library's own types are never taken up by name (two versions of a module remain two sets of
types). A class or a `struct` taken up passes the same layout check as a live entry. Once
the matches are decided, `dl_take_up_retired` puts the taken-up entries back into service;
at unloading, or if the loading fails, `dl_retire_taken` retires what the library used
outside its range, except what a loaded library still references. This is safe even if
objects of the old library survive: the taken-up entry has the same content, and a
descriptor designates no code (its methods are a name and a signature, the vtable is built
by name). Only each library's own types still make the table grow (test
`vm/dynlib_types_taken_up_after_unload`: ten libraries that import `encoding.json` fit in
4,096 entries).

**References, vtables and ids kept as values.** A function reference to the unloaded library
resolves to `NULL` (its id is never reused, 17.4). `unload_generation` invalidates the
runtime's vtable cache (`kqvm_cpu_get_or_build_vtable`). The VM's vtables (`vm->vtables`,
pointers `const kqvm_fn_t*`) keep the `generation` of their class's entry: a table whose
entry was freed and taken by another class is built again. An object of a class of the
library must not receive a virtual call after the unloading (its methods are gone). The
supervision configuration cache is matched by the class's id and name. A `lang.rtti` value
(`TypeInfo._id`, a member's `_owner_id`, `Any._type_id`) carries the entry's `generation` in
its high 32 bits once the entry was freed (`kqvm_rtti_id_value`): a value kept from before is
answered as no type (`kqvm_rtti_value_id`), never as the class that took the id.

## 17.13 Invariants to preserve

- **A function as a value is an `KQVM_FNREF` reference**, resolved by
  `kqvm_vm_resolve_fnref`; never a C pointer nor a bare index stored under `address`.
- **Every indexed operand is relative to the current module**: a new opcode that reads a
  table takes that of `mod`, not that of `vm->prog`.
- **Never reallocate the program's RTTI table**: actors read it without a lock. An added
  type is served only once its facts are computed.
- **Never free an imported type a value may carry**: mark it `retired`; only the census frees
  it (17.12), and a holder of a type id outside a heap object (a cache, a transfer, a frozen
  block) must be counted by it or check the entry's `generation`.
- **Never reuse a library id**, so that a stale reference leads to a fault.
- **The slot counts of a library function are computed with the program's table**, after
  the type import: the library's table does not know the widths of the types it imports.
- **Never allocate in the heap while holding the registry lock**: the collection takes it
  to scan the libraries' globals.
- **Every relocation of an internal global address goes through `DATA_BASE_OFFSET`**,
  otherwise the library's code touches the program's globals.
- **Creating an instance: the vtable first, the object next**
  (`kqvm_cpu_new_class_instance`). Building a vtable allocates and can collect; an object
  allocated before, held by a single C variable, would be collected.
- **Every call from C into Koloq code goes through `kqvm_vm_nested_call`**, which raises
  `nested_call_depth` and places the window above the current frame.
- **Every new blocking wait** consults `kqvm_cpu_waits_in_place`.

## 17.14 Testing

| Test | Covers |
|---|---|
| `vm/tests/test_vm_modules.c` | a program (module 0) and a library (module 1) built in memory: `KQVM_FNREF`, `callr` from one module to the other, call back of a program function by the library, virtual method of a library class through `callm`, global written through the library's globals table |
| `tests/lang/modules/lang.dynlib`, `lang.reflect`, `dynlib*` | the natives, libraries compiled as `.kqd` by the sweep |
| `tests/vm/lang/programs/120_dynlib_pool_constant`, `185_dynlib_own_types`, `339_dynlib_module_globals`, `343_dynlib_class_parents` | pool constants, types, globals and classes of a library |
| `…/186_dynlib_load_unload_stress` | a loading loop, instance created by `reflect`, unloading |
| `…/187_reflect_invoke_actor_wait`, `289_nested_reflect_invoke_64`, `291_reflect_second_parent` | `invoke` to a method that waits on an actor, deep nested calls, method of a second parent |
| `…/331_compaction_dynlib_reflect` | objects held by `.kqd` code and by `Any` values, compacted |

The conformance sweep (`koloq sweep`, [19](19-tests.md)) builds as `.kqd` the libraries the
suites ask for in this way and passes `-l` to the VM. The four variants of the sweep run
them under frequent collections and compactions and under ASan: a missing root only shows
up if a collection falls at the wrong moment.
