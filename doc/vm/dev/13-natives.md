# 13. Natives and syscalls

> **In short.** A program reaches the VM's C code through two instructions.
> `syscall` is a low-level interface with two arguments, used by the base KQA
> libraries (`base/system.kqa`, `actorlib/actor.kqa`) and by the trace of an uncaught
> exception. `calln` is the native call of the standard library and of the language
> runtime: a 16-bit identifier, the arguments in slots `A+1..A+n` of the frame, the
> result in slot `A`. Natives keep their own convention: the adapter in `cpu.c` copies
> the arguments onto a **tagged stack** at the top of the stack region and points
> `cpu->r[SP]` at it; the native reads its arguments and writes its reply relative to
> `SP`. A native that may wait for a long time hands the wait to a background thread so
> that it does not block the other actors. The garbage collector does not see the C
> stack: a native that allocates twice stores its first object in a root before the
> second allocation.

| | |
|---|---|
| **Code** | `src/core/cpu.c` (`L_CALLN`, `kqvm_vm_call_native`, `L_SYSCALL`/`L_SYSCALLK`, `kqvm_vm_syscall`, `kqvm_vm_nested_find`, `kqvm_vm_nested_call`), `src/core/runtime.c` (`kqvm_native_call`, `kqvm_cpu_syscall`/`kqvm_exec_syscall`, `kqvm_native_read_stack`/`_write_stack`, `kqvm_native_is_pure`, `kqvm_cpu_blocking_start`/`_resume`, `kqvm_cpu_cast_value`), `include/kqvm/native.h` (module ranges), `include/kqvm/cpu.h` (shared helpers, nested-call hooks), `src/native/*_natives.c`, `include/kqvm/kqvm_config.h` |
| **Prerequisites** | [05 Execution](05-execution.md), [06 Calls](06-calls.md) (the native adapter, 6.6), [11 The collection](11-garbage-collector.md), [12 Compaction](12-compaction.md), [15 Actors](15-actors.md) (correlations, waiting) |

---

## 13.1 Two mechanisms, two uses

| | `syscall` | `calln` |
|---|---|---|
| Who emits it | hand-written KQA: `base/system.kqa` (dump, GC), `actorlib/actor.kqa` (`Actor.*`, `Supervision.*`, `Runtime.*`); the compiler only for `0xFE` | the compiler: for every function declared `#native(function=…, id=…)` in a `.kq` module, and on its own for the language runtime (`m[k]`, `==` on composites, `self.stop()`, a refused `cast`) |
| Instruction word | `SYSCALL` (`0xFA`, iABC: function `R[A]`, arguments `R[B]`, `R[C]`) or `SYSCALLK` (`0xFB`: function = byte `B`, arguments `R[A]`, `R[C]`) | `CALLN` (`0xA4`, iABx: `A` = result slot, `Bx` = identifier) followed by an iAx word that carries `n`, the number of arguments |
| Arguments | exactly two (`arg1`, `arg2`), raw 64-bit values | `n` slots `A+1..A+n` (a by-value composite: its tag slot and its payload slots) |
| Result | what the function writes into `cpu->r[arg2]` or `cpu->r[0]`, copied into slot `A` | the reply slot of the native stack, read back into slot `A` |
| Dispatch | `switch` in `kqvm_exec_syscall` (`runtime.c`) | `switch` in `kqvm_native_call` (`runtime.c`), then one file per module |
| Failure | unknown function: `SYSCALL` fault | identifier outside every range: `CALLN` fault, `cpu->unknown_native` set |

Both are compiled `switch` statements, with no registration table at run time. A
module is removed at compile time by its flag `KQVM_ENABLE_<MODULE>` (`kqvm_config.h`,
all 1 by default): its identifiers then fall into the default case and make the VM
fault.

## 13.2 `syscall`

`L_SYSCALL` and `L_SYSCALLK` synchronise the frame (`SYNC`), then call
`kqvm_vm_syscall(vm, &R[A], function, arg1, arg2)`. The functions of
`kqvm_exec_syscall` return their result in a runtime register, as their convention
requires: `kqvm_vm_syscall` bridges it to the slot.

```mermaid
flowchart TB
    S["kqvm_vm_syscall"] --> C["dest = arg2 if &lt; 19, else 0<br/>saves cpu->r[0] and cpu->r[dest],<br/>sets them to {int8, 0}"]
    C --> E{"function 0xFE?"}
    E -->|"yes"| X["cpu->r[EXC] = vm->regs[0]<br/>(the VM's current exception)"]
    E -->|"no"| N
    X --> N["kqvm_cpu_syscall → kqvm_exec_syscall"]
    N -->|"0"| F(["instruction fault"])
    N -->|"1"| R["cpu->r[dest] changed? otherwise cpu->r[0]?<br/>the value and its tag go into slot A"]
    R --> RS["cpu->r[0] and cpu->r[dest] restored"]
```

| function | Effect | Arguments |
|---|---|---|
| `0xFF` | does nothing (the dump is not implemented; called by `__koloq_system_dump_stack`) | ignored |
| `0xFE` | prints on stdout the trace of the current exception (`kqvm_dump_stack_trace`), then each `cause` under "Caused by:" (16 levels at most) | `arg1`: maximum number of frames, 0 = all |
| `0x10` | GC control ([11.7](11-garbage-collector.md#117-interfaces), `kqvm_exec_syscall_gc`): `0`–`3` full/young/mature/old collection (returns the objects freed), `10` compaction (returns the objects moved), `20` statistics (does nothing, writes no result); any other sub-function: fault | `arg1`: sub-function; `arg2`: number of the register that receives the count (`INT32`) |
| `0x200`–`0x224` | actor administration, through `kqvm_exec_syscall_admin` (see [16](16-supervision.md)). Defined functions: `0x200`–`0x208`, `0x210`–`0x211`, `0x220`, `0x222`–`0x224` | depends on the function; without an actor registry, fault |

`__koloq_system_gc_collect` (`base/system.kqa`) passes `arg2 = 0`: the count arrives
in `cpu->r[0]`, then in the function's slot (`syscall r1, r2, r3` then `ret r1`).

**The `0xFE` trace is part of the program's output.** The compiler wraps the body of
`main` in a catch-all `try` region whose handler prints "Koloq VM: Uncaught exception"
(native `io_println`), then executes `SYSCALLK` with function `254` and ends with
`halt 1` (`kqtc.codegen.function`). The trace read is the one the throw recorded on
the exception object (`stack_trace`, `kqvm_vm_record_throw_site`,
[09](09-exceptions.md)), resolved through the debug section of the `.kqx` or `.kqd`
concerned; the source line is read back from disk, and the trace degrades without it.
The outermost frame, which belongs to no Koloq function, prints as "Koloq VM boot".

## 13.3 The path of a `calln`

```mermaid
flowchart TB
    C["L_CALLN: n = Ax of the next word<br/>A+1+n &lt;= frame_size, else fault"] --> AD["SYNC; kqvm_vm_call_native<br/>(arguments on the native stack, 13.4)"]
    AD --> N["kqvm_native_call(cpu, id)"]
    N -->|"0x0501 0x0502 0x0504 0x0505"| AW["waiting on futures"]
    N -->|"0x0506 0x0507"| AC["actor_stop,<br/>actor_schedule_timer_delayed"]
    N -->|"0x0503 0x0520–0x0525"| RQ["language runtime:<br/>map_require, equality, index_of,<br/>compiler exceptions"]
    N -->|"default"| RG{"id in the range<br/>MIN..MAX of an enabled module?"}
    RG -->|"yes (map tested first)"| D["kqvm_native_dispatch_&lt;module&gt;<br/>local switch on its own ids"]
    RG -->|"no"| U(["unknown_native = 1, CALLN fault"])
    D -->|"id missing from the switch"| F(["CALLN fault"])
    D --> H["handler: reads the native stack,<br/>computes, writes the reply"]
    H --> R["back in L_CALLN:<br/>the reply read back into slot A"]
```

- Thirteen identifiers are direct `case`s of `kqvm_native_call`, because they touch
  the internal structures of the CPU and of the actors, or because the compiler emits
  them on its own: the four future waits, the two actor operations (`ACTOR_STOP`,
  `ACTOR_SCHEDULE_TIMER_DELAYED`), and seven natives of the language runtime
  (`ROOT_MAP_REQUIRE`, `ROOT_EQUALS`, `ROOT_ARRAY_INDEX_OF`, `ROOT_TYPE_CAST_FAILED`,
  `ROOT_STRING_BOUND_FAILED`, `ROOT_EXCEPTION_TO_STRING`, `ROOT_ENUM_CAST_FAILED`).
  See [14.2](14-native-catalogue.md#142-actor-waiting-on-futures-stop-timer) and [14.3](14-native-catalogue.md#143-root-the-language-runtime).
- Everything else goes through a range comparison per module
  (`KQVM_NATIVE_ID_<M>_MIN` / `_MAX`, in `native.h`), then through the `switch` of the
  module's file. The identifiers of a function are `#define`s private to that file.
  The range of the map runtime (`0x0510`–`0x0519`) is tested first: it is the most
  frequent, and it has no flag.
- The identifiers of `fs.watch` are **included** in the range of `fs`:
  `kqvm_native_dispatch_fs` delegates to `kqvm_native_dispatch_fs_watch`. A module range
  may also contain holes (`math`, `io`, `net`, `ffi`, `reflect`, between the blocks of
  `crypto`): the module's `switch` refuses them.

**A handler's return contract.** `1`: handled (including "has yielded", signalled by
`cpu->has_pending_yield`). `0`: failure. Usually the handler has set
`KQVM_STATUS_FAULTED` and `fault_opcode = KQVM_OP_CALLN`; `os_exit` sets
`KQVM_STATUS_HALTED` (and `halt_code`) to end the program through the same path; a
native that throws an exception (13.5) leaves `KQVM_STATUS_FAULTED` with
`cpu->last_uncaught_exc_addr`.

**What `L_CALLN` does on return**, in this order:

```mermaid
flowchart TB
    R["return from kqvm_vm_call_native"] --> H{"status HALTED?"}
    H -->|"yes (os.exit)"| END(["the loop returns HALTED"])
    H -->|"no"| UK{"failure and unknown_native?"}
    UK -->|"yes"| FU(["fault_native_id = id, fault"])
    UK -->|"no"| EX{"FAULTED with<br/>last_uncaught_exc_addr?"}
    EX -->|"yes"| RR["kqvm_vm_reraise_uncaught:<br/>thrown through the VM's try regions"]
    EX -->|"no"| P1{"failure of a pure native?"}
    P1 -->|"yes"| C1["full collection, second call"]
    P1 -->|"no"| HE
    C1 --> HE{"heap_exhausted?"}
    HE -->|"yes"| C2["pure native: full collection, new call<br/>still exhausted: compaction and calln retried<br/>impure native: fault"]
    HE -->|"no"| P2{"failure?"}
    C2 --> P2
    P2 -->|"pure"| CP(["compaction, calln replayed"])
    P2 -->|"impure"| FF(["fault"])
    P2 -->|"no"| Y{"has_pending_yield and<br/>self_actor->await_active?"}
    Y -->|"yes"| PC["pc -= 2: calln will be re-executed"]
    Y -->|"no"| YI
    PC --> YI{"has_pending_yield?"}
    YI -->|"yes"| YD(["the loop returns YIELDED"])
    YI -->|"no"| OK(["next instruction"])
```

**Re-execution.** When a native yields (a wait on futures, a blocking native, 13.6)
with `await_active` set, `L_CALLN` moves `pc` back two words, the `CALLN` word and its
extension: on resumption, the **same** `calln` runs again. Its arguments are still in
slots `A+1..A+n` of the frame, and the adapter copies them identically onto the native
stack: the reply slot falls at the same offset from `SP`. The native recognises the
resumption (`kqvm_cpu_blocking_resume`) and writes the result there. Resumption after a
compaction (`COMPACT_RETRY_OR_FAULT(2)`) moves `pc` back in the same way.

## 13.4 The calling convention

On the program side, a native call is an instruction like any other: the compiler
places the arguments in the slots that follow the result slot, then emits
`calln d, N, n`.

```
move    r6, a               ; argument 0 in d+1
move    r7, b               ; argument 1 in d+2
calln   r5, 0x0520, 2       ; r5 = root_equals(a, b)
```

On the native side, the convention is the runtime's: a **tagged stack**, addressed from
`cpu->r[SP]`. `kqvm_vm_call_native` (`cpu.c`) builds it at the top of the actor's stack
region ([2.4](02-memory.md#24-the-stack-region), [6.6](06-calls.md#66-natives-the-adapter)):

1. It finds where each argument starts in the window (a by-value composite takes
   `1 + ⌈width / 16⌉` slots), 64 arguments at most.
2. It zeroes a **reply area** of 64 bytes (`KQVM_NATIVE_REPLY_BYTES`) at
   `stack_top - 64`, and checks that the space needed stays above the highest window in
   use; otherwise the call fails (fault).
3. It pushes the arguments below the reply area, **the last one first**: each slot
   receives 2 bytes of tag then the value, at the width of its tag (`kqvm_stack_push`);
   a composite receives its tag then its bytes, copied from its payload slots.
4. It sets `cpu->r[SP]` and `vm->native_sp` on the first argument, calls
   `kqvm_native_call`, then gives `cpu->r[SP]` back its value and resets `native_sp`
   to 0.
5. It reads the reply area back into slot `A`: a `NONE` tag, or a tag 0 followed by
   zeros (nothing was written), leaves the slot untouched; a by-value composite fills
   slot `A` (tag) and its payload slots, 62 bytes at most; any other value is decoded
   (`kqvm_slot_decode`) into slot `A`.

Seen from the native:

```
 increasing addresses ─────────────────────────────────────────────►
  SP                 SP+d0              SP+d0+d1           stack_top-64      stack_top
  ┌──────────────────┬──────────────────┬───────┬──────────┬─────────────────┐
  │ arg0             │ arg1             │  …    │ argN     │ reply area      │
  │ tag u16 | value  │ tag u16 | value  │       │          │ 64 zero bytes   │
  └──────────────────┴──────────────────┴───────┴──────────┴─────────────────┘
    each slot: 2 bytes of tag then the value, width rounded up to 4
```

- `kqvm_native_read_stack(cpu, delta, &size)` reads the slot at `SP + delta`, without
  touching `SP`, and returns its aligned width: add it to `delta` to reach the next
  argument, then the reply slot.
- `kqvm_native_write_stack(cpu, delta, value)` writes the reply at `SP + delta`.
- A native without arguments writes its reply at `delta = 0`.
- The reply slot arrives **zeroed**: its tag is 0 (`int8`), not the result's type. A
  native that wants to store a root there chooses the tag itself (13.5).

Example: `root_array_index_of(a: array<T>, v: ptr) -> int32`.

```c
size_t d0, d1;
kqvm_val_t arr = kqvm_native_read_stack(cpu, 0, &d0);     /* arg0 at SP       */
kqvm_val_t v   = kqvm_native_read_stack(cpu, d0, &d1);    /* arg1 at SP+d0    */
…
kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_INT32, found));
```

**A by-value composite** (struct, tuple) takes its real width in the slot:
`2 + size`, rounded up to 4.

```
  slot of a struct argument { int32 x; int32 y; string s }   (size 16)
  ┌─────────┬───────────────────────────────────────────────┬────┐
  │ tag u16 │ x (4)   y (4)   s (8)                         │ 2  │   20 bytes
  └─────────┴───────────────────────────────────────────────┴────┘
            ▲                                                padding
            └── address returned by kqvm_native_read_stack
```

- `kqvm_native_read_stack` then returns `{tag, address of the bytes in the slot}`, that
  is `SP + delta + 2`. There is neither copy nor allocation: the native reads the bytes
  in place. The slot lives until the native returns, and the collector treats the
  references it contains as roots (13.5).
- `kqvm_native_write_stack` receives `{composite tag, address of its bytes}` and
  **copies** the bytes into the reply slot (zeroed first). The adapter in turn copies
  them into the frame's slots.

**The runtime registers.** `cpu->r[]` is not the program's state: the VM reads only
`r[SP]` (during a native) and, for a `syscall`, `r[0]` and `r[arg2]`. A native reads
its arguments through `SP`, never through a register.

Common helpers, declared in `cpu.h`:

| Helper | Role |
|---|---|
| `kqvm_string_bytes(mem, addr, &len)` | bytes and length of a `string` (never NUL-terminated) |
| `kqvm_cpu_alloc_string_result(cpu, bytes, len)` | allocates a `string`; 0 if the heap is exhausted |
| `kqvm_array_load`, `kqvm_array_create`, `kqvm_find_dynamic_array_type` | read or create an array; find the dynamic `array<T>` type already registered |
| `kqvm_cpu_new_class_instance` | create a complete instance (vtable and hidden words installed) |
| `kqvm_cpu_throw_standard_exception_by_name(cpu, opcode, name)`, `kqvm_cpu_throw_exception_with_message` | throw a standard language exception (by its mangled name) |
| `kqvm_cpu_root_push` / `_get` / `_pop` | hold a heap object across an allocation (13.5) |
| `kqvm_nested_find_hook`, `kqvm_nested_call_hook` | run a Koloq function from a native (13.8) |

## 13.5 Writing a new native

**Checklist.**

1. **Identifier.** It comes from the declaration `#native(function="…", id=0x…)` of the
   `.kq` module (or from the compiler, for a runtime native) and must fall in the
   module's range. The `.kqx` format has no renumbering: the C identifier is the one
   the compiler emits in the `Bx` of `calln`. The toolchain's catalogue is
   `toolchain/kqtc/format/natives/natives.kq`: add the identifier and the name
   there (the compiler also accepts an identifier it does not know).
2. **Registration.** `#define KQVM_NATIVE_ID_<NAME>` and a `case` in the `switch` of
   `kqvm_native_dispatch_<module>`; the `default` faults. If the identifier exceeds the
   range, raise `KQVM_NATIVE_ID_<M>_MAX` in `native.h`. For a **new module**: the
   `MIN`/`MAX` pair and the prototype in `native.h` under `KQVM_ENABLE_<M>`, the flag in
   `kqvm_config.h`, the range test in `kqvm_native_call`, the file in `CORE_SRC`
   (`Makefile`) and `KQVM_CORE_SOURCES` (`CMakeLists.txt`), and if the module keeps a
   global state, `kqvm_<m>_module_init` / `_destroy` called by `src/main.c`
   (`kqvm_modules_init` / `kqvm_modules_destroy`), before the program is loaded and the
   workers are started. **Then run `vm/tools/gen_native_ids.sh`**, which rewrites
   `src/core/native_ids.c`: the list of the VM's natives, which the verifier reads to
   refuse at load time a `calln` to a native the VM does not have (rule V-N1). The gate
   (C tests) fails on an out-of-date table ("KO: the native ids table").
3. **Arguments and reply.** Read in order with `kqvm_native_read_stack`, write the reply
   at the sum of the widths read.
4. **Soft failure.** A module native does not throw an exception for invalid data: it
   returns a sentinel (`-1`, `""`, `false`, empty array) that the `.kq` module turns
   into an exception. Only an argument of an impossible type (which the compiler has
   already excluded) faults. The natives that throw (`root_*_failed`,
   `root_map_require`, the waits with a timeout) go through
   `kqvm_cpu_throw_exception_with_message`: the object is built in the heap, set in
   `cpu->last_uncaught_exc_addr`, the CPU goes `FAULTED`, and `L_CALLN` throws it
   through the VM's `try` regions (`kqvm_vm_reraise_uncaught`, which gives it the VM's
   vtable word, [09](09-exceptions.md)).
5. **Allocation.** Always through `kqvm_cpu_heap_alloc` or a helper that calls it. If it
   returns 0, the heap is exhausted: write nothing at address 0 (it is the DATA
   section), finish cleanly and return 0; `L_CALLN` collects, replays a pure native or
   faults.
6. **Roots.** See below.
7. **Pure or not.** If the native can be replayed without a visible effect, add it to
   `kqvm_native_is_pure`.
8. **Blocking or not.** If it may wait for an unbounded time, follow 13.6.
9. **Global state.** Protected by a mutex: several actors call the same native from
   different workers.
10. **System.** Every system call goes through the PAL (`include/kqvm/pal.h`,
    `src/pal/pal_posix.c`, `src/pal/pal_win32.c`), never through a platform `#ifdef`
    in the native.
11. **Tests.** The module's conformance programs (`tests/lang/modules/<module>/`); a
    C unit test assembles its words by hand (`tests/test_vm_objects.c`, 13.10).

### Roots: what a C variable does not protect

Every call to `kqvm_cpu_heap_alloc` may start a collection. The GC roots are the frame
slots, the native stack, the VM's register slots, the globals and a few CPU fields
([11.4](11-garbage-collector.md#114-marking)); each one is read **with its type**. During a
native, `kqvm_vm_stack_walk` walks the tagged region `[native_sp, stack_top)` in addition
to the frames. The C stack is not part of them: an address held only in a local
variable of the native is invisible, and the object it designates is swept.

**Rule: a native stores an object it has just allocated in a root before any other
allocation.** It has two roots: its reply slot, and the CPU's root stack
(`kqvm_cpu_root_push`, 16 entries, `KQVM_MAX_NATIVE_ROOTS`, LIFO; read it back with
`kqvm_cpu_root_get` after each allocation, as compaction rewrites the entry).

```mermaid
sequenceDiagram
    participant N as native
    participant H as heap
    participant P as reply slot (native stack)
    N->>H: allocates A
    N->>P: writes A under a reference tag
    Note over P: A is a typed root
    N->>H: allocates B (may collect)
    Note over H: A survives, the collection marked it from the slot
    N->>P: reads A back from the slot
    N->>H: links A to B (B becomes reachable through A)
```

The **tag** under which the root is written matters as much as the write:

| Tag of the slot | What the collector does | Use |
|---|---|---|
| a reference type (`string`, array, class, `pointer<T>`) | marks the object according to that type | the stored object **is** the result, of that type |
| `KQVM_TYPE_OBJREF` (tag 20, internal to the VM, never emitted by a compiler) | marks the object from its header, whatever its type | temporary root: the stored object is not the result yet (map header in `root_map_create`, block of a composite being filled in `ffi`, intermediates of `reflect`) |
| `KQVM_TYPE_ADDRESS` | **nothing**: an `address` root is opaque | never to hold a heap object |

Example, `root_map_create`: it allocates the map header, writes it into its reply slot
under the tag it finds there if that is a user type, otherwise under `OBJREF` (the slot
arrives zeroed: that is `OBJREF`), and only then allocates the bucket array and links
it to the header.

The other ways to be safe:

- **A single allocation.** Compute the whole result in a C buffer, then allocate it in
  one go (`crypto`, `hash`, `compress`).
- **Initialise before publishing.** An array of references stored in the reply slot
  is zeroed first: the collector walks its slots as soon as it sees it
  (`root_map_keys`).
- **Suspend collections** (`cpu->gc_suspended++` / `--`) during a copy that creates
  several unlinked objects (the `serialize` decoder). Under suspension, an allocation
  failure signals nothing: the native tests `cpu->suspended_alloc_failed` at the end and
  calls `kqvm_cpu_signal_heap_exhausted` itself.
- **The arguments are already roots**, twice: in slots `A+1..A+n` of the caller's
  frame, and in their copies on the native stack, for the whole call.

**Addresses and compaction.** A collection moves nothing. A compaction moves objects
and rewrites the roots, not the C variables ([12](12-compaction.md)). It does not run
in the middle of a native, unless the native sets `cpu->alloc_may_compact` around its
allocations (`root_map_create`, `root_map_put`): `kqvm_cpu_heap_alloc` then compacts in
place when the allocation fails. Such a native reads back from the stack, after each
allocation, every heap address it still needs. In every case, compute
`cpu->mem->buf + address` at each access, without keeping the C pointer across an
allocation.

### Pure and replayable natives

When a native fails or exhausts the heap, `L_CALLN` decides according to
`kqvm_native_is_pure(id)` (13.3):

- **pure**: a full collection (`kqvm_gc_collect_old`), then a second call; if it fails
  again, `COMPACT_RETRY_OR_FAULT(2)` compacts the heap and brings `pc` back to the
  `CALLN` word, which runs again from the start. At most two compactions in a row on
  the same instruction (`vm->compact_retry_pc`, `compact_retry_count`); a successful
  call resets the count (`RETRY_OK`). Neither under suspended collections nor under a
  nested call: fault;
- **impure**: fault, and `src/main.c` prints `kqvm: out of heap … retry with a larger
  --heap-size` if `heap_exhausted` is set.

A native is pure if its only effect is its reply slot:

| Pure | Not pure |
|---|---|
| `root_map_create`, map reads (`0x0513`, `0x0514`, `0x0516`, `0x0518`, `0x0519`), all of `convert`, `text` except `sb_new`/`sb_append` (`0x0709`, `0x070A`; the heap `StringBuilder`, `0x070F`–`0x0711`, is pure), one-shot `hash`, `regex` except `compile`/`free`, in-memory `compress`, all of `serialize`, all of `lang.rtti`, `unicode` `0x1B01`–`0x1B0B` and `0x1B0D`–`0x1B0E` | whatever consumes an input (`read_line`), writes outside, draws a random number, keeps a C state from one call to the next (handle table, hash stream, `StringBuilder`) or runs Koloq code (`reflect.invoke`) |

## 13.6 Blocking natives

An actor worker runs several actors in turn on the same thread
([15](15-actors.md)). A native that waits for stdin, a file lock, a subprocess or a
socket would block every actor of that worker. These natives therefore delegate the
wait to a detached thread and make the actor yield, with the same correlation
machinery as actor replies.

**Required shape of a blocking native:**

```c
static int kqvm_native_x(kqvm_cpu_t* cpu) {
    if (kqvm_cpu_blocking_resume(cpu, KQVM_NATIVE_ID_X)) {
        return 1;                       /* resumption: the reply is already written */
    }
    size_t d0;
    kqvm_val_t arg = kqvm_native_read_stack(cpu, 0, &d0);
    x_ctx_t* ctx = pal_alloc(sizeof *ctx);   /* filled from arg; freed by work */
    return kqvm_cpu_blocking_start(cpu, KQVM_NATIVE_ID_X, /*has_reply*/1, d0, x_work, ctx);
}
```

`work` has the type `kqvm_blocking_work_fn`:
`kqvm_val_t work(kqvm_cpu_t*, void* ctx, int* out_faulted)`. A `void` native passes
`has_reply = 0` (`sys_sleep`, `proc_communicate`).

```mermaid
sequenceDiagram
    participant A as actor (worker)
    participant C as calln
    participant T as detached thread
    participant R as actor registry
    A->>C: 1st pass
    C->>C: blocking_resume returns 0
    C->>R: new correlation
    C->>C: await_active=1, await_native_id, await_reply_delta
    C->>T: pal_thread_create_detached(job)
    C->>R: register_native_waiter
    alt work has already finished
        R-->>C: value
        C->>A: writes the reply and continues
    else work is still running
        C->>A: has_pending_yield; L_CALLN moves pc back 2 words, the VM returns YIELDED
        Note over A: the worker moves on to other actors
        T->>T: work(cpu, ctx, &faulted)
        T->>R: resolve_reply (or fail_reply)
        R->>A: pending_wait_native_value = value, wake-up
        A->>C: 2nd pass of the same calln, arguments copied identically
        C->>C: blocking_resume writes the reply at await_reply_delta
        C->>A: the reply goes into slot A, next instruction
    end
```

- **Waiting in place.** `kqvm_cpu_blocking_start` calls `work` directly, without a
  thread, in three cases: on the root actor or under a nested call
  (`kqvm_cpu_waits_in_place`: `self_actor == NULL` or `nested_call_depth > 0`), without
  an actor registry, or without a concurrent scheduler. Then nothing else shares this
  thread, or C frames below forbid yielding.
- **`work` may allocate on the actor's heap** (a `string` for `read_line`) even from
  the detached thread: the actor sleeps until the resolution, and no other thread
  touches its heap. The returned value waits in `cpu->pending_wait_native_value` until
  the resumption, where `kqvm_cpu_blocking_resume` copies it into the reply slot. This
  field is a root: the collection marks it (`kqvm_gc_scan_registers`) and compaction
  rewrites it.
- **Failure.** If `work` sets `*out_faulted`, the correlation fails; on resumption, the
  actor's CPU faults with the `CALLN` opcode (not an exception of the callee). A failure
  to create the thread or the correlation faults in the same way.
- `ctx` belongs to `work`, which frees it, whatever thread runs it.
- A native that blocks only in some cases decides before calling
  `kqvm_cpu_blocking_start`: a non-blocking `fs_lock` and a `proc_pipe_ready` with a
  zero timeout reply in place.

Natives that use this mechanism (full list in [chapter 14](14-native-catalogue.md)):
`sys_sleep`, `io` `read_line`/`read_char`/`stdin_read`, `fs_lock`,
`fs_watch_poll`/`close`, seven natives of `process`, `term_read_raw`, `net_resolve`,
`link_adopt`. The calls on a socket take the reactor's path below instead.

### Socket calls: the I/O reactor

A detached thread per waiting call costs a thread and its stack for as long as the peer is
silent: a server holding 10,000 idle connections held 10,000 threads. The calls on a socket
(`accept`, `recv_socket`, `connect`, `send`, `recv`, `peek`, `sendto`, `recvfrom` of
`net.socket`; `handshake`, `send`, `recv`, `recv_text`, `shutdown` of `net.tls`) go through
`kqvm_cpu_io_start` (`include/kqvm/io.h`, `src/core/io_reactor.c`) instead: one thread for
the whole process waits for all of them.

```c
static const kqvm_io_ops_t x_ops = {x_attempt, x_abort};
...
return kqvm_cpu_io_start(cpu, KQVM_NATIVE_ID_X, /*has_reply*/1, d0, fd, timeout_ms, &x_ops, ctx);
```

The native gives two functions instead of one `work`:

| function | contract |
|---|---|
| `attempt(cpu, ctx, &again, &faulted)` | the call **without waiting**. Done: its value, `ctx` freed. Would wait: `*again` set to `KQVM_IO_READ` or `KQVM_IO_WRITE` (what for), the value ignored, `ctx` kept for the next attempt -- which carries what the call already did (bytes sent, a connect in progress, a cut UTF-8 character) |
| `abort(cpu, ctx, reason, &faulted)` | the call's value when it cannot complete: `KQVM_IO_ABORT_TIMEOUT` (its deadline passed; it ends as the system's own time limit would, cause `EAGAIN`) or `KQVM_IO_ABORT_CLOSED` (its socket is being closed, or it could not be armed); `ctx` freed |

The first resumption is the same as a blocking native's: `kqvm_cpu_blocking_resume` at the
top of the native, the value deposited by the resolving thread.

**The path of a call.**

```mermaid
flowchart TB
    S["kqvm_cpu_io_start"] --> R{"reactor in this process?"}
    R -->|yes| A["attempt, in the actor's thread"]
    A -->|"done or failed"| W["reply written, next instruction"]
    A -->|"would wait"| Q{"actor on a concurrent worker,<br/>not in place, not deterministic?"}
    R -->|no| B
    Q -->|yes| J["job: correlation, deadline in the heap,<br/>socket armed once; the actor yields"]
    Q -->|no| B["kqvm_cpu_blocking_start(io_wait_work):<br/>attempt, pal_socket_wait, attempt…"]
    J --> E["reactor thread: event -> attempt again<br/>(done: resolve; would wait: re-arm)"]
    J --> D["deadline or close -> abort, resolve"]
```

- **The attempt first.** Most calls find their bytes waiting or room to write: they end in
  the actor's thread, with no correlation and no yield.
- **In place.** The root, a nested call, the deterministic mode and a VM without a
  concurrent scheduler wait in their own thread (`io_wait_work`): attempts separated by
  `pal_socket_wait` on the one socket, under the call's deadline. Without a reactor (a
  system with no poller), an actor's call takes `kqvm_cpu_blocking_start`'s detached thread
  as before, and the socket, blocking in the system, waits inside the attempt.
- **The reactor** (`reactor_main`) is started by the first call to
  `kqvm_io_reactor_available` (a CAS `0 -> 2 -> 1`, or `-1` when `pal_poller_open` gives
  NULL) and never stopped, as the blocking calls' threads are never joined. It holds one PAL
  poller ([`pal_poller_*`](01-overview.md#src): epoll with `EPOLLONESHOT`, kqueue with
  `EV_ONESHOT`), a min-heap of deadlines and the list of live jobs, under one mutex. Each
  socket is armed for one event in one direction; a spurious event costs one more attempt.
- **Ownership.** Only the reactor thread resolves and frees a job, after every event of a
  wait: a job a deadline or a close ended may still be among those events, and is skipped
  there by its state. A resolution may happen before the actor has yielded:
  `register_native_waiter` then returns the value at once, as in 13.6.
- **Close.** `kqvm_io_closing(fd)` runs before the descriptor is closed (`close`, `release`,
  the module's destruction, `tls_close`): it removes the registration and hands the job to
  the reactor, which aborts it with `KQVM_IO_ABORT_CLOSED` -- before the number can be
  reused by another socket. From Koloq this cannot happen while a call waits (a `Socket` is
  exclusive, so no other actor holds it): it serves the VM's shutdown.
- **The socket's mode.** With a reactor, every socket of `net.socket` is non-blocking in the
  system (`kqvm_net_system_mode`, at creation, adoption and `accept`); the mode Koloq sees
  (`set_blocking`) is the slot's flag, read by the attempt. The time limit (`set_timeout`)
  is the slot's `timeout_ms`, the job's deadline. A socket handed to another language
  (`net.link`'s plain lane, `kqvm_link_take`) is put back to blocking first.
- **TLS** runs `SSL_*` in the attempt: `WANT_READ` / `WANT_WRITE` become `*again`. The
  encryption of every waiting session runs on the reactor thread. A session's reader and
  writer can be in two actors, and OpenSSL takes one caller at a time: each call into an
  `SSL` holds the session's own lock (`io_lock`), taken before the table's mutex, and never
  across a wait. For that the socket under a session never blocks in the system, reactor or
  not (`kqvm_tls_start` sets it non-blocking again at each call where there is no reactor),
  so a call that would wait returns, lets the lock go, and waits in `kqvm_cpu_io_start`.
  A close, a shutdown or a link taking the session empty its slot under that lock; a call
  that then finds the slot empty ends as for a closed socket.
- **`KQVM_NO_IO_REACTOR`** (set to anything) makes `kqvm_io_reactor_available` answer 0: the
  process runs as on a system without a poller, each wait in a thread of its own. The tests
  of that path use it (`net.tls/reader_and_writer_no_reactor`).

## 13.7 `cast` to `STRING`

Interpolation `"{expr}"` and `cast<string>(x)` compile to `cast d, string` (`CAST`,
`0xAC`). `L_CAST` handles itself whatever needs no text, then passes the rest to
`kqvm_cpu_cast_value` (`runtime.c`, `kqvm_cast_value`), which is not a native but shares
their way of allocating (`kqvm_cpu_alloc_string_result`) and throws through the same
path (`RERAISE_UNCAUGHT_OR_END`).

| Source | Text produced |
|---|---|
| `STRING` | the slot stays as it is (`L_CAST`: same type, nothing to do) |
| `ADDRESS` | the slot is retagged `STRING`, without conversion |
| typedef | the type it names (`kqvm_rtti_true_type_id`) |
| `pointer<T>` | the pointed value is loaded (`L_CAST`), then converted |
| signed integer | decimal (`kqvm_format_i64`) |
| unsigned integer (and the internal tags `INTERIOR`, `OBJREF`) | decimal (`kqvm_format_u64`) |
| `FLOAT32`, `FLOAT64` | `kqvm_format_float` (below) |
| `BOOL` | `true` / `false` |
| `CHAR`, `WCHAR` | the code point encoded in UTF-8 (`kqvm_utf8_encode_codepoint`, 1 to 4 bytes) |
| enum | retagged `INT32` at the start of `kqvm_cast_value`: the underlying integer, never the name |
| other | not supported: fault |

**`kqvm_format_float`** produces the shortest decimal form that reads back exactly
through `strtod`. The notation is chosen first, by **magnitude**: fixed decimal if
`1e-4 ≤ |v| < 1e16` (tries of `%.*f` from 0 to 20 fractional digits), scientific
otherwise (`%.*e`, from 0 to 17 digits). An integral float keeps `.0` (`4.0`); `nan`,
`inf`, `-inf`, `0.0` and `-0.0` are written as such.

| Value | Text |
|---|---|
| `10.0` | `10.0` |
| `0.1` | `0.1` |
| `0.017453292519943295` | `0.017453292519943295` (18 fractional digits) |
| `1e16` | `1e+16` |

> **Why magnitude and not `%g`?** `%g` chooses the notation from the requested
> precision: the search would stop at `1e+01` for `10.0`, which reads back exactly
> from precision 1.

## 13.8 Calling Koloq code from a native

`reflect.invoke`/`call`/`create`, the `ffi` callbacks and the `__init__` of a loaded
library run a Koloq function through the hooks that `cpu.c` installs when the VM is
initialised (`kqvm_vm_init_common`):

| Hook (`cpu.h`) | Function (`cpu.c`) | Role |
|---|---|---|
| `kqvm_nested_find_hook(cpu, symbol, &target)` | `kqvm_vm_nested_find` | finds the function `Class@method_<sig>` or free function, in the program then in each loaded module; returns its reference (`fnref`), the types of its parameters (`self` first) and its return type (`kqvm_nested_target_t`) |
| `kqvm_nested_call_hook(cpu, fnref, has_self, self, args, n, ret_type, &ret)` | `kqvm_vm_nested_call` | runs the function synchronously and returns its result |
| `kqvm_vm_frames_hook(cpu, frames, max)` | `kqvm_vm_frames_now` | the live frames at the native's site (`lang.rtti.stack_trace`) |

`kqvm_vm_nested_call` pushes a call above the frame the native was called from
(`vm->base`/`vm->fn` are up to date: `L_CALLN` did `SYNC`):

```
 slots (increasing addresses ►)
  vm->base                  vm->base + frame_size
  ┌────────────────────────┬───────────┬──────┬──────┬───┬──────┬─────────────
  │ caller's frame         │ result    │ self │ arg0 │ … │ argN │ rest of the
  │ (the calln's one)      │ (top slot)│ if has_self  │   │      │ window, at 0
  └────────────────────────┴───────────┴──────┴──────┴───┴──────┴─────────────
                                        ▲ callee's base
```

1. It saves `base`, `fn`, `pc`, `depth`, `message_done`, `native_sp` and `rest_sp`.
2. It pushes a `callinfo` entry whose return is the **sentinel** (`vm->sentinel_word`),
   like the root frame of an actor message, zeroes the window, stores `self` (tagged
   `ADDRESS`) then the arguments there; a by-value composite (a `kqvm_val_t` holding
   the address of its bytes) is copied into its tag slot and its payload slots.
3. It increments `cpu->nested_call_depth` and calls `kqvm_vm_run` until the return on
   the sentinel sets `message_done`, or the CPU leaves the `RUNNING` state.
4. It reads the result in the `top` slot: a by-value composite is copied into a new
   heap block and returned by its address; anything else is returned as it is. Then it
   restores everything it saved, even after a fault.

Meanwhile, `nested_call_depth > 0`:
- a wait in the callee (`await`, `future_wait`, `all_responses`, a blocking native)
  blocks the thread in place instead of yielding, because yielding would unwind
  through the native's C frames;
- `kqvm_gc_compact` refuses to run, and `COMPACT_RETRY_OR_FAULT` faults
  ([12.6](12-compaction.md#126-when-compaction-runs));
- `vm->native_sp` is 0: the collector does not walk the outer native's native stack,
  and a native called by the nested code reuses the same area at the top of the stack.

**An exception leaving the callee does not cross the native.** The walk of the `try`
regions (`kqvm_vm_raise`) stops at the sentinel: the exception is uncaught for this
call, the CPU stays `FAULTED` with `last_uncaught_exc_addr`, and the call returns 0.
`lang.reflect` then returns 0 in turn: `L_CALLN` rethrows the exception through the
`try` regions of the native's caller. An `ffi` callback, which no Koloq frame awaits on
the other side of the C code, sets the CPU back to `RUNNING` and returns a null value.

A native that calls Koloq code applies the root rule with even more care: the callee
allocates freely. Every object the native wants to find again after the call is
reachable from its arguments (in the caller's frame), or stored in its reply slot
**after** the call.

## 13.9 Invariants to preserve

- **A native reads its arguments through `SP`, never through a register of
  `cpu->r[]`**, and does not modify `cpu->r[SP]` without restoring it: the adapter
  restores it, but the reply slot is read at a fixed address.
- **A native does not pop its arguments**: the native stack is rebuilt at each call by
  `kqvm_vm_call_native`.
- **An allocated object is made reachable (reply slot, root stack, field of an
  already reachable object) before any other allocation**, because the GC ignores the
  C stack and a second allocation may sweep the first object.
- **A temporary root is never tagged `address`**, because the collector does not
  follow an `address` root: it carries a reference type, or `KQVM_TYPE_OBJREF`.
- **An object published in a root is already initialised** (reference slots zeroed),
  because the collector walks it at the next allocation.
- **Never keep the address of a composite argument's slot beyond the call**, nor a
  `cpu->mem->buf + address` pointer across an allocation.
- **Keep nothing in the native stack across a nested call**: the called code places
  its own arguments there, and the collector does not walk it meanwhile.
- **Set `alloc_may_compact` only in a native that reads all its addresses back after
  each allocation**, because compaction rewrites the roots and not the C variables.
- **A blocking native calls `kqvm_cpu_blocking_resume` before reading its
  arguments**: on resumption, it is re-executed from the start with the same arguments
  in place, and must not restart its work.
- **Never add to `kqvm_native_is_pure` a native that has an effect outside its reply
  slot**: it would run twice after a collection or a compaction.
- **After an allocation failure, write nothing at address 0.**
- **A composite result fits in the reply area**: 62 bytes at most
  (`2 + width ≤ KQVM_NATIVE_REPLY_BYTES`), otherwise the adapter refuses the call.
- **An identifier never changes**: it is engraved in the `.kqx` and `.kqd` files
  already compiled.
- **Module ranges do not overlap**, except `fs.watch` inside `fs`, delegated by the
  `switch` of `fs`. A range added in `kqvm_native_call` after a range that contains it
  would never be reached.

## 13.10 Testing

| Test | Covers |
|---|---|
| `tests/test_vm_objects.c` | `calln` on hand-assembled programs: `math`, `StringBuilder` (`0x070F`–`0x0711`, its heap byte array), map (`0x0510`–`0x0514`), reading back the reply |
| `tests/test_vm_actors*.c` | actor waits (`acallw`, `fwait`), timers, supervision |
| `tests/test_gc_roots.c` | typed roots, including the opacity of an `address` root |
| conformance programs `tests/lang/modules/<module>/` | each module end to end, compiled by `kqc` and run by `kqvm`: this is the main coverage of the natives, the blocking natives and the syscalls |

A native that allocates several objects also goes through the conformance sweep under
the stress binaries ([11.9](11-garbage-collector.md#119-testing-the-collector),
[12.9](12-compaction.md#129-testing-and-measuring)):

| Binary | What it forces | What it reveals |
|---|---|---|
| `bin/kqvm_gcstress` | a young collection every 64 allocations | a root forgotten between two allocations |
| `bin/kqvm_compactstress` | a compaction every 128 allocations, between two instructions | an address not rewritten |
| `bin/kqvm_asan_compactstress` | both, plus ASan/UBSan and heap validation (`KQVM_HEAP_VALIDATE`) | an object held only by a root that the typed walk does not see |

A forgotten root shows up only when a collection falls between the two allocations: a
green ordinary sweep proves nothing for such a native.
