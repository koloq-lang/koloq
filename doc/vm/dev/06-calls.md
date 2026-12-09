# 6. Calls and frames

> **In short.** A function runs in a **window** of `frame_size` slots. To call, the caller
> writes the arguments into its slots `A+1…`: the callee's window **starts at `A+1`**, so
> its parameters are already in place and nothing is copied. The return writes the result
> into slot `A` of the caller (and the following slots for a composite). The return
> address, the caller's base and its function are **not** in the slots: they live in the
> VM's call stack (`callinfo`), in C memory. Six instructions call Koloq code (`callk`,
> `callb`, `callx`, `callr`, `callm`) or a native (`calln`); natives and syscalls receive
> their arguments through the runtime convention, which the adapter in `cpu.c` prepares
> for them.

| | |
|---|---|
| **Code** | `src/core/cpu.c` (`ENTER_CALL`, `L_CALLK`…`L_RET0`, `kqvm_vm_call_native`, `kqvm_vm_syscall`, `kqvm_vm_nested_call`, `kqvm_vm_nested_find`, `kqvm_vm_resolve_fnref`, `kqvm_vm_frames_at`), `include/kqvm/vm.h` (`kqvm_ci_t`, `kqvm_fn_t`, `KQVM_FNREF`), `src/core/runtime.c` (`kqvm_native_call`, `kqvm_cpu_syscall`) |
| **Prerequisites** | [02 Memory](02-memory.md) (the slot, the stack region), [05 Execution](05-execution.md) |

---

## 6.1 The window

A function (`kqvm_fn_t`, [04.6](04-loading.md#46-the-function-table)) declares the number of slots it
touches, `frame_size` (at most 255: a slot number fits in a byte), not counting the windows
of its callees. Its slots, from `base`:

```
 base + 0 … param_count-1    parameters (self in 0 for a method); a composite by
                             value takes its tag slot then ⌈width/16⌉ payload slots
 base + param_count …        locals, then temporaries
 base + frame_size - 1       last slot of the function
```

`param_count` counts the **slots** of the parameters, not the parameters: the loader
computes it from their types ([04.6](04-loading.md#46-the-function-table)); `params` keeps the number of
declared parameters. For `dot(a : Vec, b : Vec)` with a two-slot `Vec`, `a` is in 0–1, `b`
in 2–3, and `param_count` is 4.

**A call at `A`**: the caller places its arguments in `A+1`, `A+2`…; the callee's window
starts at `base + A + 1`; the result arrives in `A`. Example: in `fib` (`frame_size` 5, `n`
in slot 0), `callk r1, fib, 1` reads its argument in `r2`.

```
 window of fib (caller)                      window of fib (callee)
 ┌──────┬──────┬──────┬──────┬──────┐
 │ 0: n │ 1    │ 2    │ 3    │ 4    │        base' = base + 2
 └──────┴──▲───┴──┬───┴──────┴──────┘
           │      │ n-1, written by sub r2, n, 1
           │      └────────────────────────▶ ┌──────┬──────┬──────┬──────┬──────┐
           │                                  │ 0: n │ 1    │ 2    │ 3    │ 4    │
     ret_slot = 1                             └──────┴──────┴──────┴──────┴──────┘
     (the result)                             slots 1..4 emptied on entry
```

Windows **overlap**: the callee's starts inside the caller's and may extend past it, since
`frame_size` excludes the callees' windows. During the call, the caller's slots `A+1…` are
the callee's. The root walk takes the overlap into account: each slot is handed to the
collector only once ([11](11-garbage-collector.md)).

**On entry**, `ENTER_CALL` empties (tag `KQVM_SLOT_EMPTY`, value 0) the slots
`[param_count, frame_size)` of the new window: a local not yet written never holds an old
reference that the collector would follow. The parameters are not touched: the caller has
just written them.

## 6.2 `callinfo`: the call stack

```c
typedef struct kqvm_ci {
    const uint32_t* ret_pc;   /* the caller's resumption word */
    kqvm_slot_t* base;         /* the caller's window */
    const kqvm_fn_t* fn;       /* the caller's function */
    uint16_t ret_slot;        /* A: where to write the result, relative to base */
} kqvm_ci_t;
```

`vm->calls[0 .. depth)` are the callers; the current frame is in `vm->base`, `vm->fn`,
`vm->pc` (and in the local variables of `kqvm_vm_run`). The stack starts with 1024 entries
and doubles on demand (`kqvm_vm_grow_calls`). It is in C memory, outside the arena: a
program can neither read nor overwrite a return address.

`ENTER_CALL(callee)`, shared by `callk`, `callb`, `callx`, `callr` and `callm`:

```mermaid
flowchart TB
    A["nbase = base + A + 1"] --> B{"nbase + callee.frame_size<br/>beyond the region?"}
    B -->|yes| X(["stack_exhausted = 1, FAULT"])
    B -->|no| C{"depth == call_cap?"}
    C -->|"yes, and growing fails"| X
    C -->|no| D["calls[depth++] = { pc, base, fn, A }"]
    D --> E["slots [param_count, frame_size) emptied"]
    E --> F["base = nbase ; fn = callee ; pc = callee.code ;<br/>mod = callee's module"]
```

`mod` follows the function: a call to a function of another module makes the callee's
`callk`, `getf`, `loadg`… count in **its** tables ([6.9](#69-function-references-and-modules)).

## 6.3 The call forms

| Instruction | Form | Target | Failure |
|---|---|---|---|
| `callk A, Bx` | iABx | `mod->fns[Bx]`, a function of the module | index outside the table: fault |
| `callb A, Bx` | iABx | `mod->fns[Bx]`: the method of a base, `super<B>.m`, without dispatch | same |
| `callx A, Bx` | iABx | `mod->imports[Bx]`, a function of a library bound at load time ([04.8](04-loading.md#48-imports-and-binding)) | entry missing or unbound: fault |
| `callr A, B` | iABC | the function reference in `R[B]` (`kqvm_vm_resolve_fnref`) | `R[B]` null: `NullPointerException` (`call of a nil function value`); reference that designates nothing: fault |
| `callm A, Bx` | iABx | slot `Bx` of the vtable of the object in `R[A+1]` (`self`) | `self` null: `NullPointerException` (`method of a nil object`); empty slot: fault |
| `calln A, Bx` + `iAx n` | iABx | the native with identifier `Bx`, with `n` arguments in `R[A+1..A+n]` | 6.6 |

`callk` and `callb` run the same code: the difference is in what the compiler puts there
(a method of a base class called directly by `callb`).

**`callm`** reads the first word of the object (`kqvm_vm_object_vtable_word`):

- an **even** word is `(index + 1) << 1` into `vm->vtables`: the function is
  `vtables[index].fns[Bx]`, a function of any module;
- an **odd** word is the hidden word of a **view** (a parent placed after the first one,
  multiple inheritance): the VM finds the whole object, takes its class's secondary table
  for this parent (`kqvm_vm_secondary`), and **rewrites `self`** in `R[A+1]` with the
  address and type of the sub-object that implements the method;
- a zero word (an object that came from another heap, whose copy cleared the word) is
  rebuilt from the object's header, then written into the object.

Vtables, views and their construction are in [chapter 08](08-classes.md).

## 6.4 The return

| Instruction | Effect |
|---|---|
| `ret A` | copies `1 + fn->ret_slots` slots from `R[A]` to the caller's `ci->base + ci->ret_slot`, then restores its frame |
| `ret` (`RET0`) | restores the caller's frame without writing anything: its slot `A` keeps what it held |

`ret_slots` is 0 for a scalar or a reference, and the number of payload slots of a
**composite by value** otherwise: the struct comes back whole, tag slot and payload, with a
`memmove`. The callee's window always starts at `A+1`: on return, a composite result
overwrites the first argument slots, which are dead at that point.

Example (`main` calls `add(a, a)`, a 16-byte `Vec`, two slots; `frame_size` 9): `$c1`
receives the result in 4–5, the arguments `$c2` and `$c3` are in 5–6 and 7–8, the window of
`add` starts at 5.

```
        mov $c2, a#165                               ; 34: MOVE   -- copies 2 slots
        mov $c3, a#165                               ; 35: MOVE
        callk $c1, add, 2                            ; 36: CALLK
        mov v#192, $c1                               ; 37: MOVE
```

**End of a call started from C.** When `ret_pc` is the sentinel word
(`&vm->sentinel_word`), the call was started by an actor message or by a nested call: the
return sets `vm->message_done = 1`, does `SYNC()` and leaves `kqvm_vm_run` with `RUNNING`.
The result is then in the slot the `callinfo` entry designated (`stack[0]` for a message).
The sentinel word is a `halt`: if it were executed, the program would stop instead of
reading beyond it.

**Return of the entry function** (`depth == 0`): the program stops
([5.3](05-execution.md#53-the-loop-kqvm_vm_run)).

## 6.5 Overflow

Nothing but a call makes the stack grow: a function touches only its `frame_size` slots.
`ENTER_CALL` therefore checks, at every call, that the callee's window fits below the
reserved slots at the top of the region (`nbase + frame_size <= stack + stack_slots`).
Otherwise it sets `cpu->stack_exhausted` and faults **before** writing anything; the
synchronised frame is the caller's. `main.c` prints:

```
kqvm: stack overflow at opcode 0xA0 in <function> at word N -- an endless recursion, or retry with a larger --stack-size
```

A call stack that cannot double (`pal_alloc` refused) ends the same way. A nested call
(6.8) checks the space too and fails cleanly.

## 6.6 Natives: the adapter

A native is C code (`src/native/`). It keeps the runtime convention: it reads its
arguments from a **tagged stack** starting at `cpu->r[SP]`, argument 0 at `SP`, the next
ones above, and writes its result into a **reply slot** above them (`cpu.h`,
`kqvm_native_read_stack`). `kqvm_vm_call_native(vm, &R[A], n, id)` prepares this stack for
it from slots `A+1…`:

```
 stack_top ─────────────────────────────────────────────────────────────┐
 [stack_top-64, stack_top)   reply area, 64 bytes, zeroed               │
 below it                    argument n-1 … argument 1, argument 0      │ native stack
                             ▲ cpu->r[SP] = vm->native_sp               │
 ───────────────────────────────────────────────────────────────────────┘
 further down: the function windows, which grow up from stack_base
```

1. **Where each argument starts.** A composite by value takes its tag slot and its payload
   slots; the native therefore receives `n` values, not `n` slots. At most 64.
2. **Space.** The end of the current frame (`base + frame_size`) plus the size of the
   arguments and of the reply area must stay below `stack_top`; otherwise the call fails.
3. **Encoding**, from the last argument to the first: a scalar value or a reference through
   `kqvm_stack_push` (4 bytes of tag, the value, rounded to 4), a composite by its tag then
   its bytes, rounded to 4 ([02.4](02-memory.md#24-the-stack-region)).
4. **Call.** The natives' `SP` is saved, then set to the bottom of the area;
   `vm->native_sp` records it, so that the collector walks `[native_sp, stack_top)` during
   the call; `kqvm_native_call(cpu, id)` dispatches to the native (`runtime.c`). On return,
   `native_sp` goes back to 0 and `SP` to its value.
5. **Reply.** A `NONE` tag, or a reply slot left at zero, leaves `R[A]` as it was: the
   native returns nothing. A composite (at most 62 bytes) is copied into slots `A+1…` and
   `R[A]` takes its tag; any other value is decoded (`kqvm_slot_decode`) into `R[A]`.

**What `calln` does with the result** (`L_CALLN`, after `SYNC()`):

```mermaid
flowchart TB
    C["kqvm_vm_call_native"] --> H{"status HALTED?<br/>(os.exit)"}
    H -->|yes| E(["return: end of the program"])
    H -->|no| U{"failure and unknown native?"}
    U -->|yes| F1(["fault_native_id = Bx, FAULT"])
    U -->|no| X{"an exception not caught<br/>by the runtime?"}
    X -->|yes| R["rethrown through the VM's try blocks<br/>(kqvm_vm_reraise_uncaught)"]
    X -->|no| P{"failure of a pure native?"}
    P -->|yes| G["full collection, new call"]
    P -->|no| T
    G --> T{"heap_exhausted?"}
    T -->|"yes: pure"| G2["collection, new call;<br/>still exhausted: compaction and replay"]
    T -->|"yes: impure"| F2(["FAULT"])
    T -->|no| Y{"suspension asked for<br/>by a blocking native?"}
    Y -->|yes| B["pc -= 2, YIELDED"]
    Y -->|no| N(["NEXT"])
```

A **pure** native (`kqvm_native_is_pure`) only reads its arguments and builds its result:
calling it again has no effect, hence the new attempts after a collection or a compaction.
A native that consumes an input, writes an output or keeps state on the C side is never
replayed. The details of natives, their roots and their exceptions are in
[chapter 13](13-natives.md).

**Limitation.** The argument area is not reserved: it grows down from `stack_top - 64` over
the `vm->regs` slots (2.4), which sit just below the reply area. A native's arguments
therefore first overwrite `regs[15]`, the last parked exception, then the previous ones;
beyond about 256 bytes of arguments, EXC. The adapter only checks the space above the
windows.

## 6.7 Syscalls

`syscall A, B, C` calls the function numbered `R[A]` with `R[B]` and `R[C]`;
`syscall A, k, C` (`SYSCALLK`) takes the number from byte `B` and its arguments from `R[A]`
and `R[C]`. Syscalls (`kqvm_cpu_syscall`, `runtime.c`) write their result into a runtime
register: `r[arg2]` when `arg2` is a register number (less than 19), otherwise `r[0]`.
`kqvm_vm_syscall` bridges the two:

1. saves `r[0]` and `r[dest]`, sets them to `int8` 0;
2. for `0xFE` (dumping the trace of an uncaught exception), copies EXC (`vm->regs[0]`) into
   `r[EXC]`, which this syscall reads;
3. calls `kqvm_cpu_syscall`; a failure faults;
4. if `r[dest]`, otherwise `r[0]`, has changed, copies its tag and value into `R[A]`;
5. restores both registers.

The list of syscalls is in [chapter 13](13-natives.md) and, for those of the actors, in
[chapter 16](16-supervision.md).

## 6.8 Calling Koloq code from C

A native that runs Koloq code (`reflect.invoke`, an FFI callback) goes through two hooks
that `kqvm_vm_init_common` installs:

| Hook | Function in `cpu.c` | Role |
|---|---|---|
| `kqvm_nested_find_hook` | `kqvm_vm_nested_find(cpu, symbol, &target)` | finds the function `Class@method_<sig>` or a free function by its name (the program, then each loaded module); returns its reference, the types of its declared parameters (`self` first), its return type |
| `kqvm_nested_call_hook` | `kqvm_vm_nested_call(cpu, ref, has_self, self, args, n, return_type, &result)` | runs the function synchronously and returns its result |

`kqvm_vm_nested_call` pushes a frame **above the current frame** (that of the `calln` which
called the native; its `SYNC()` made it current):

```
 base of the native's caller
 │  … its window (frame_size slots) …  │ top: result slot       │ window of the called function …
                                       ▲                         ▲
                       ci->ret_slot = top - base         base = top + 1
                       ci->ret_pc = &sentinel_word
```

1. checks the space (`top + 1 + frame_size`) and the call stack;
2. saves `base`, `fn`, `pc`, `message_done`, `depth`, `native_sp` and `rest_sp`;
3. pushes a `callinfo` entry whose return is the **sentinel word**, empties slot `top` and
   zeroes the new window;
4. writes `self` (tag `ADDRESS`) then the arguments; a composite by value is copied into
   its slots from the address the native gives;
5. sets `native_sp = 0`, increments `cpu->nested_call_depth`, and loops on
   `kqvm_vm_run(vm, 0)` until `message_done` or a status other than `RUNNING`;
6. restores everything; the result is slot `top`. A composite is copied into a heap block,
   returned by its address: the native receives it as a runtime value.

An exception that the function does not catch **stops at the sentinel**: `kqvm_vm_raise`
never unwinds past a sentinel `ret_pc`, sets `vm->uncaught` and the CPU becomes `FAULTED`.
The native fails, and the `calln` that called it rethrows the exception through its
caller's `try` blocks (`RERAISE_UNCAUGHT_OR_END`). An exception never crosses a C frame.

Under a nested call, `nested_call_depth > 0`: the VM does not compact there
([5.7](05-execution.md#57-safe-points)) and an actor does not suspend there, because C frames of the
calling native are still on the thread's stack. The natives called by the nested function
reuse the native area at the top of the region: the outer native keeps nothing in its
argument stack across the call.

## 6.9 Function references and modules

A running program is a set of **modules**: the executable is module 0, each loaded dynamic
library a following identifier ([04.11](04-loading.md#411-modules)). A **function reference**
(a value of function type, the operand of `callr`, the method identifier of an actor
message) designates a function of any module:

```
 bit 63   62   61   60   59 ……………………… 32   31 …………………………………… 0
 ┌────┬────┬────┬────┬───────────────────┬───────────────────────────┐
 │ 0  │ 0  │ 0  │ 1  │ module id (28)    │ index in its function     │
 │    │    │    │    │                   │ table (32)                │
 └────┴────┴────┴────┴───────────────────┴───────────────────────────┘
          KQVM_FNREF(module, index) = bit 60 | module << 32 | index
```

| Point | Rule |
|---|---|
| Null value | 0, without bit 60: `callr` throws `NullPointerException` |
| Who builds it | `loadfn A, Bx` (`KQVM_FNREF(mod->id, Bx)`); the loader, for a `K[]` constant of function type (`kqvm_program_function_refs`) or a relocation to an imported function; `kqvm_vm_fnref_of(vm, fn)` on the C side |
| Who reads it | `kqvm_vm_resolve_fnref`: module 0, the program; otherwise `prog->modules[id]`, or the library registry (`kqvm_dynlib_by_id`) |
| The other high bits | 63: a vtable slot in an actor method identifier; 62: a library code address (`KQVM_CODE_ADDR`), in the entries of a stack trace |

A library function received as a value thus runs in its own module, wherever it is called
from, and a program function passed to a library is called back the same way. Vtables
hold `kqvm_fn_t*` pointers of any module.

## 6.10 The call stack of a trace

`kqvm_vm_frames_at(vm, word, frames, max)` lists the live frames, from the deepest to the
outermost: the current frame at the given word, then each caller at its call word
(`ret_pc - 1`), up to the root of a message or a nested call (the sentinel), then a last
`unknown` frame that stands for the VM itself (printed `Koloq VM boot`).

| Field of `kqvm_call_frame_t` | Value |
|---|---|
| `fn_offset` | the start word of the function; `KQVM_CODE_ADDR(id, word)` for a library module, so that the printer finds its debug section |
| `call_offset` | the word of the call or of the `throw`, encoded the same way |
| `fp` | 0 |
| `fn_name` | the demangled name of the function |

Two users: `kqvm_vm_record_throw_site`, which fills the `stack_trace` of an exception (at
most 100 frames, [09](09-exceptions.md)), and `kqvm_vm_frames_hook` (`kqvm_vm_frames_now`),
which gives a native the frames it was called from.

## 6.11 Invariants to preserve

- **The callee's window starts at `A+1`**, and the caller has written the arguments there
  before the call: nothing is copied on entry.
- **Every slot beyond the parameters is emptied on entry**, because the collector follows
  any slot whose tag is a reference.
- **`frame_size` covers every slot a function touches**, otherwise an instruction would
  write into a callee's window or beyond the overflow check.
- **Overflow is checked at the call, before writing**, on the callee's whole window: it is
  the only moment the stack grows.
- **A return address never goes into the arena**: it is in `callinfo`.
- **A composite return copies `1 + ret_slots` slots**; a caller that receives a composite
  reserves these slots from `A`.
- **An exception does not cross the sentinel word**: a call started from C ends by its
  return, or in failure with `vm->uncaught`, which the C caller handles.
- **A native reads its arguments from the native stack and nothing else**: the adapter is
  the only bridge between the slots and this convention, in both directions.
- **A function reference carries bit 60**: 0 stays the null value, and index 0 of module 0
  is not confused with it.
- **`mod` follows the current function**: every block that changes the frame (call,
  return, exception, compaction, debugger) recomputes it.

## 6.12 Testing

| Test | Covers |
|---|---|
| `tests/test_vm_core.c` | calls, returns, recursion (`fib`) |
| `tests/test_vm_objects.c` | composite arguments and returns, natives through the adapter |
| `tests/test_vm_views.c` | `callm` through a view, rewriting of `self` |
| `tests/test_vm_modules.c` | function references between modules, `callr` of a library function, callback of a program function, `callm` to a library method |
| `tests/test_vm_exceptions.c` | exception thrown in a callee, caught in the caller; uncaught exception |
| conformance sweeps | every call the compiler emits ([19](19-tests.md)) |
