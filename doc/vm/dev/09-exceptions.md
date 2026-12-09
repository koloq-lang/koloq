# 9. Exceptions

> **In short.** The `try` statements of a function are a **static table** of its function
> record ([4.6](04-loading.md#46-the-function-table)): for each clause, the range of words it covers, the
> word of the handler, that of the `finally` and the accepted exception type. No run-time
> state follows the entry into and exit from a `try`. Raising means looking up, in the
> table of the current function, the innermost `try` that covers the word of the raise,
> then, if it does not take the exception, walking up the C call stack (`callinfo`) and
> starting again at the caller's call word. A `try` that does not catch but has a
> `finally` runs that block first, the exception **parked** in a reserved slot, and
> `finally_end` raises it again towards the enclosing `try` statements. The exception
> keeps the stack trace of the place where it was raised.

| | |
|---|---|
| **Code** | `include/kqvm/vm.h` (`kqvm_try_t`, fields `regs`, `parked`, `finallies`, `uncaught` of `kqvm_vm_t`); `src/core/cpu.c` (`kqvm_vm_raise`, `kqvm_vm_throw_named`, `kqvm_vm_record_throw_site`, `kqvm_vm_frames_at`, `kqvm_vm_drop_parked`, `kqvm_vm_reraise_uncaught`, `kqvm_vm_will_catch`, `kqvm_vm_object_type`, macros `THROW_NAMED`, `RAISE_OR_END`, `RERAISE_UNCAUGHT_OR_END`, blocks `L_TRY`, `L_TRYEND`, `L_FINALLY`, `L_FINALLYEND`, `L_THROW`, `L_RETHROW`, `L_EXC`); `src/core/program.c` (`kqvm_parse_functions`: the `try` table); `src/core/runtime.c` (`kqvm_cpu_throw_exception_with_message`, `kqvm_raise_or_propagate`, `kqvm_dump_stack_trace`) |
| **Prerequisites** | [05 Execution](05-execution.md), [06 Calls](06-calls.md) (`callinfo`, sentinel), [08 Classes](08-classes.md) (inheritance), [11 The collection](11-garbage-collector.md) (roots) |

---

## 9.1 What the compiler produces

```
fn main() -> int32 {
    try { throw Exception() }
    catch (e : Exception) { g = g + 1 }
    finally { g = g + 1 }
}
```

gives (`kqdis` excerpt, numbered words):

```
        try L69, L73, koloq_exception   ; 61: TRY       clause 0: [62, 68), handler 69, finally 73
        newobj r6, koloq_exception      ; 62
        mov r8, r6                      ; 63
        callk r7, koloq_exception@init, 1  ; 64
        throw r6                        ; 65: THROW
        try_end                         ; 66: TRYEND
        jmp L73                         ; 67
        try L77, L77,                   ; 68: TRY       clause 1: [69, 73), finally 77, type none: accepts nothing
    L69:
        exc e                           ; 69: EXC       e = the exception
        add g, g, 1                     ; 70
        jmp L73                         ; 71
        try_end                         ; 72: TRYEND
    L73:
        finally                         ; 73: FINALLY   normal path
        add g, g, 1                     ; 74
        finally_end                     ; 75: FINALLYEND
        jmp L80                         ; 76
    L77:
        finally                         ; 77: FINALLY   path of an exception that crosses the catch
        add g, g, 1                     ; 78
        finally_end                     ; 79: FINALLYEND
    L80:
```

- The code of the `finally` is emitted twice: one copy for the normal path, one for an
  exception raised in the `catch` (a second `try` region, with no accepting clause, whose
  `finally` is the second copy).
- `try` and `try_end` are **markers** for the debugger and the disassembler: at run time,
  `L_TRY` and `L_TRYEND` do nothing. The region comes from the table.
- `finally T` (`L_FINALLY`) names the `try` whose block begins; `finally_end`
  (`L_FINALLYEND`) ends the block (9.5).
- `catch` and `finally` are ordinary code. The handler reads the exception through
  `exc d`.
- The compiler wraps the whole body of `main` in a catch-all `try` (`try L87`, first word
  of `main`): its handler prints `Koloq VM: Uncaught exception`, then does
  `syscall 0xFE` (9.8) and `halt 1`.

A `break`, `continue` or `return` that leaves a `try` runs a copy of the `finally` code
before jumping: the VM has nothing to undo, no state follows the region.

## 9.2 The `try` table and the VM's state

Each function carries `tries[try_count]` (`kqvm_try_t`), read by `kqvm_parse_functions`:

```c
typedef struct kqvm_try {
    uint32_t start, end;      /* [start, end) in TEXT word indices */
    uint32_t handler;         /* word of the handler */
    uint32_t finally_;        /* word of the finally; UINT32_MAX: none */
    kqvm_type_id_t exc_type;   /* 0: catch-all; KQVM_TYPE_NONE: accepts nothing (finally only) */
} kqvm_try_t;
```

The clauses of one `try` statement share `start` and `end` and follow one another in the
table, in source order. A nested `try` is strictly inside the one that encloses it: the
innermost `try` that covers a word is the one with the largest `start`. Positions are
TEXT word indices: the current word of a frame is `fn->start + (pc - fn->code) - 1`
(`kqvm_vm_pc_index`, `pc` being already past the instruction).

The exception state of each VM (the root, each actor):

| Field of `kqvm_vm_t` | Role |
|---|---|
| `regs[0]` | the architectural register **EXC**: the exception taken by the last handler, or in flight. A tagged slot, at the top of the stack region ([2.4](02-memory.md#24-the-stack-region)) |
| `regs[1 + i]`, `parked[i] = {depth, try_index}`, `parked_count` | the exceptions **parked** while a `finally` runs, `KQVM_MAX_PARKED` (15) at most |
| `finallies[i] = {depth, try_index}`, `finally_count` | the `finally` blocks in progress, the innermost last, 15 at most |
| `uncaught` | the exception no handler took (0 otherwise) |

`depth` is the call-stack depth (`vm->depth`) of the frame concerned: an entry belongs to
one precise frame.

## 9.3 Raising: `kqvm_vm_raise`

`throw`, `rethrow`, `finally_end`, the VM's standard exceptions (9.6) and the re-raise of
an exception coming from a native (9.7) all go through
`kqvm_vm_raise(vm, exc, type, pc_index, max_start)`. `max_start` is `UINT32_MAX` for a
raise; for the re-raise of a `finally_end`, it is the `start` of the `try` whose `finally`
has just ended, which excludes this `try` and those it contains.

```mermaid
flowchart TB
    S(["raise exc at word p"]) --> H["KQVM_DEBUG_EXCEPTION_HOOK<br/>raise: kqvm_vm_record_throw_site (9.8)"]
    H --> B{"in fn: a try that covers p<br/>with start < max_start?<br/>the largest start wins"}
    B -->|no| U{"root frame (depth 0)<br/>or caller = sentinel?"}
    U -->|yes| X(["vm->uncaught = exc, EXC = exc<br/>return 0"])
    U -->|no| P["pop a callinfo:<br/>caller's base, fn, pc<br/>kqvm_vm_drop_parked(depth)<br/>p = word of the call, max_start = ∞"] --> B
    B -->|yes| C{"a clause of this try accepts?<br/>(table order)"}
    C -->|yes| CA["kqvm_vm_drop_parked<br/>EXC = exc<br/>pc = handler"] --> R(["return 1"])
    C -->|no| F{"this try has a finally?"}
    F -->|yes| FP["park exc in regs[1 + n]<br/>EXC = exc<br/>pc = finally"] --> R
    F -->|no| M["max_start = start of this try"] --> B
```

**A clause accepts** if its type is 0 (catch-all), is the type of the exception, or is an
ancestor of it (`kqvm_rtti_is_from`). The type is the **dynamic** type: `throw` reads it
in the object header (`kqvm_vm_object_type`, which follows a view to the object,
[8.2](08-classes.md#82-multiple-inheritance-views)). Within a `try`, the clauses are tested in table order: the
first one that accepts wins, and an inner `try` always comes before an outer `try`.

**Walking up a frame** touches no slot: `vm->base`, `vm->fn` and `vm->pc` take back the
values of the caller's `callinfo` ([6.2](06-calls.md#62-callinfo-the-call-stack)), and the search resumes at the
word of the call. The callee's slots stay where they are, beyond the caller's frame; the
next call overwrites them.

**The boundary.** The search stops at the entry frame (`depth` 0) and at any frame whose
return leads to the sentinel (`ret_pc == &vm->sentinel_word`): the root of an actor
message, or that of a nested call started by a native ([6.8](06-calls.md#68-calling-koloq-code-from-c)). An
exception never crosses the C code of a native.

**After a handler**, the caller (`RAISE_OR_END`, `THROW_NAMED`) reloads `base`, `fn`,
`pc` and the module from the VM and continues. Without a handler, it sets
`cpu->last_uncaught_exc_addr = vm->uncaught`, `status = FAULTED` and returns.

## 9.4 `throw`, `rethrow`, `exc`

| Instruction | Block | Effect |
|---|---|---|
| `throw s` | `L_THROW` | raises the object of `R[s]` at the current word; a null `R[s]` raises `koloq_null_pointer_exception` ("throw of a nil reference") |
| `rethrow` | `L_RETHROW` | raises EXC (`regs[0]`) again at the current word, with its type; null EXC: fault. The original trace is kept (9.8) |
| `exc d` | `L_EXC` | `R[d] = regs[0]` |
| `try T`, `try_end` | `L_TRY`, `L_TRYEND` | nothing |

EXC is not reset to 0 at the end of a `catch`: it keeps the last exception taken until the
next raise.

## 9.5 `finally`

A `finally` block is entered by two paths:

```mermaid
stateDiagram-v2
    direction LR
    [*] --> Normal
    Normal --> Finally_normal: end of the body or of a catch<br/>(the compiled code jumps to the finally)
    Normal --> Finally_parked: raise that no clause<br/>of this try accepts
    Finally_normal --> Normal: finally_end without a parked exception
    Finally_parked --> Search: finally_end re-raises<br/>the parked exception
    Search --> Finally_parked: next finally, further out
    Search --> Catch: a clause further out accepts
    Catch --> Normal
```

- **`finally T`** pushes `{depth, T}` onto `finallies` (fault beyond 15, or if `T` is not
  an index of the table).
- **`finally_end`** pops the top entry. If the parked exception at the top has the same
  `depth` and the same `try_index`, it is removed from `regs[1 + n]` and raised again by
  `kqvm_vm_raise(…, start, start)`: the search resumes at the `try` statements that enclose
  this `try`, in the same frame and then in the callers. Otherwise, `finally_end` does
  nothing more: it was the normal path, or a `finally` reached some other way.

```mermaid
sequenceDiagram
    participant C as compiled code
    participant V as kqvm_vm_raise
    participant P as regs / parked
    C->>V: throw exc (inner try with no accepting clause)
    V->>P: park exc {depth, inner try}
    V-->>C: pc = inner finally
    C->>C: finally T: finallies += {depth, T}
    C->>V: finally_end: same try → re-raise
    V->>P: remove exc
    Note over V: search in the try statements that enclose T
    V->>P: park exc (outer try, finally only)
    V-->>C: pc = outer finally
    C->>V: finally_end
    V-->>C: pc = caller's catch, EXC = exc
```

The pairing by `{depth, try_index}` means that a `finally_end` of a `try` nested in the
`finally` block, or of a function called by it, never re-raises the exception of another
`try`.

**A parked exception is dropped** by `kqvm_vm_drop_parked(vm, depth, start)`:

- when a handler takes another exception: the parked exceptions of deeper frames, and
  those of the same frame whose `try` starts at or after the `try` that catches
  (statements the unwinding has left);
- when a frame is left by the unwinding: all those of this frame and of deeper ones;
- the `finallies` entries deeper than the frame go with them.

An exception raised in a `finally` block therefore replaces the one in transit.

## 9.6 The VM's standard exceptions

`THROW_NAMED(name, message)` calls `kqvm_vm_throw_named(vm, name, message, pc_index)`:

```mermaid
flowchart LR
    A["class by its mangled name<br/>(kqvm_rtti_find_type_by_name)"] --> B["kqvm_cpu_new_class_instance"]
    B --> C["VM's vtable word<br/>(KQVM_VTABLE_WORD)"]
    C --> D["message: instance rooted<br/>(kqvm_cpu_root_push),<br/>string allocated, message field"]
    D --> E["kqvm_vm_raise at the current word"]
```

The function returns 0 if the program does not register the class, if the allocation fails
or if nobody catches; the instruction then faults, or ends the program on the uncaught
exception.

| Exception (`name`) | Raised by |
|---|---|
| `koloq_division_by_zero_exception` | integer `div`, `mod` (`DIVI`, `DIVIK`, `MODI`, `MODIK`, `FDIVI`, `DIVL`…, `FDIVL`), `DIVF`, `MODF` on a zero divisor. The unsigned divisions (`DIVU32`, `MODU32`, `DIVU64`, `MODU64`) fault. |
| `koloq_index_out_of_bounds_exception` | `geti`, `seti`, `getrange`, `str_get`, `str_slice` out of bounds (with the index and the length in the message), `pop` on an empty array, a negative bit shift |
| `koloq_null_pointer_exception` | `getf`, `setf`, `len`, `cap`, `geti`, `seti`, `push`, `pop` on a null reference; `callm` on a null object; `callr` on a null function value; `throw` of a null reference; a null pointer read as a value by `cast` |
| `koloq_type_cast_exception` | `cast` of a class to a class it does not derive from, of an actor to another class, of a number to a class or an array; a conversion of `kqvm_cpu_cast_value` that fails (a string that does not parse) |
| `koloq_actor_exception` | a `spawn` refused by the class's `.actor` descriptor; a wait that would close a cycle of waits ([15](15-actors.md)) |

## 9.7 Exceptions raised by a native

A native, a `cast` delegated to the runtime or an actor wait raise through the shared
runtime: `kqvm_cpu_throw_exception_with_message` builds the object (with a heap vtable,
[8.4](08-classes.md#84-the-vms-method-tables)), `kqvm_raise_or_propagate` chains `cause` from the EXC register
**of the CPU**, then sets `cpu->last_uncaught_exc_addr` and returns 0: the CPU is
`FAULTED`. The actor engine does the same for the failure of a callee or an expired wait
timeout (`kqvm_actor_raise_callee_failure`).

Back in the loop, `RERAISE_UNCAUGHT_OR_END` (after `calln`, `cast`, `acallw`, `fwait`)
calls `kqvm_vm_reraise_uncaught`: the exception is raised again in the VM, at the word of
the instruction, as if it had been raised there. The function replaces word 0 of the
object with the VM's vtable word, puts the CPU back in a running state (`status`,
`heap_exhausted`, `has_pending_yield`) and calls `kqvm_vm_raise`. It returns 1 if a
handler takes it, -1 if nobody does (the CPU goes back to `FAULTED`,
`last_uncaught_exc_addr = vm->uncaught`). `kqvm_vm_actor_run` makes the same call at the
start of each resumption of a message, for the failure the engine set during the wait.

## 9.8 Stack trace and cause

A raise (not a `finally_end` re-raise) first calls
`kqvm_vm_record_throw_site(vm, exc, type, pc_index)`, which fills two fields of
`koloq_exception`, found by name:

| Field | Filled if | With |
|---|---|---|
| `cause` | it is null, and the raise is a `throw` emitted in a `catch` (`THROW` with C = 1: `vm->throw_cause`, set by `L_THROW` from R[B]) that names **another** exception | the exception the `catch` handles. A `throw X from y` is never overwritten; an exception raised by the VM or by a native never receives one. |
| `stack_trace` | it is null or empty | the trace of the live frames, captured **now**. A re-raised exception therefore keeps its original raise site; an exception coming from a native, whose frames the runtime did not see, receives its own here. |

Only the compiler knows where a `catch` starts and ends: for a `throw` without `from`
written in a `catch`, it emits `THROW a, h, 1`, `h` being the slot of the exception
handled (the `catch` variable, or a temporary slot it fills with `exc` at the entry of the
handler). The chain is therefore lexical (language specification 9.3): EXC, which keeps
the last exception taken (9.4), plays no part in it.

The function sets EXC = the exception before any allocation: this is what roots it. The
array is rooted by the exception's `stack_trace` field; each address is read again after
each allocation, since a collection may have moved both.

`kqvm_vm_frames_at(vm, pc_index, frames, 100)` walks the frames from the innermost to the
root of the message or of the nested call, then adds the root of the VM:

| Field (`kqvm_call_frame_t`) | Content |
|---|---|
| `fn_offset` | the start word of the function (`fn->start`) |
| `call_offset` | the word of the raise for the first frame, the word of the call for the following ones |
| `fp` | 0 |
| `fn_name` | **demangled** name (`kqvm_rtti_demangle_name`); `"unknown"` for the root of the VM |

For a function of a loaded module, both offsets are marked with the module identifier
(`KQVM_CODE_ADDR`), so that the printer finds its DEBUG section
([17](17-libraries.md)). The array built is an `array<stack_trace_entry>`:

```
 one element (stack_trace_entry)
 +0          +8            +16      +24
 ┌───────────┬─────────────┬────────┬──────────────────┐
 │ fn_offset │ call_offset │ fp     │ name (string) ──► STR_VALUE
 │ u64       │ u64         │ u64    │                  │
 └───────────┴─────────────┴────────┴──────────────────┘
```

`kqvm_vm_frames_hook` gives natives (`lang.rtti.stack_trace()`) the same frames, taken at
the word of the `calln` in progress.

**Printing.** The guard handler of `main` (9.1) does `syscall 0xFE`. `kqvm_vm_syscall`
copies the VM's EXC into the CPU's EXC register, then `kqvm_dump_stack_trace` prints the
object's trace with the source lines (DEBUG section), then the chain of `cause` under
`Caused by:` (16 levels at most). The `"unknown"` frame prints as `Koloq VM boot`. If the
root's run still ends in a fault on an exception (`last_uncaught_exc_addr` non-zero),
`main.c` prints `kqvm: <file>: uncaught <summary>`, the summary coming from
`kqvm_cpu_exception_headline`.

## 9.9 Exceptions and GC

| Where the exception lives | Root of the GC and of compaction |
|---|---|
| EXC (`regs[0]`) | `kqvm_vm_stack_walk` walks the `KQVM_REG_SLOTS` slots of `regs` like frame slots |
| a parked exception (`regs[1 + i]`) | same; `finally_end` empties the slot it re-raises |
| `cpu->last_uncaught_exc_addr` | marked by `kqvm_gc_scan_registers`, rewritten by compaction |

`last_uncaught_exc_addr` is still read after the end of an actor message, by the reply and
by `onError` ([16](16-supervision.md)).

## 9.10 At the boundaries

- **Actor message**: the search stops at the root frame of the message; the exception is
  uncaught for this message ([16](16-supervision.md)). `kqvm_vm_actor_setup_message`
  resets `uncaught`, `parked_count`, `finally_count`, EXC and
  `cpu->last_uncaught_exc_addr` to 0 at the start of each message.
- **Nested call from a native** (`reflect`, FFI callback): same stop at the sentinel; the
  call fails, and the native that started it fails in turn. Its call site raises the
  exception again in the caller's `try` statements (9.7).
- **Debugger**: `KQVM_DEBUG_EXCEPTION_HOOK` at each raise, with the answer of
  `kqvm_vm_will_catch`, which redoes the search **without unwinding** so as to stop on an
  uncaught exception with the stack intact. The guard `try` of `main` (a catch-all whose
  `start` is the first word of the body of the entry function) does not count as a
  handler (`kqvm-dbg`, [18](18-debugger.md)).

## 9.11 Known limits

| Limit | Consequence |
|---|---|
| 15 parked exceptions at most | a 16th, parked in 15 `finally` blocks already crossed, is not caught and ends the run |
| 15 `finally` blocks in progress at most | a 16th nested `finally` faults |
| The copy of a `finally` emitted for an early exit has no RTTI block of its own | stopped in this copy, the debugger does not show its local variables |
| `syscall 0xFF` | no effect |

## 9.12 Invariants to preserve

- **The `try` table is the only source of truth.** `try` and `try_end` do nothing at run
  time; never give them an effect the raise would depend on.
- **The clauses of a `try` share `start` and `end`**, follow one another in the table in
  source order, and a nested `try` is strictly included in the enclosing one: the
  "largest `start`" rule and the re-raise by `max_start` depend on it.
- **The type of an exception is read in the heap header**, never in the slot's tag.
- **A `finally` belongs only to its `try`**: `finally T` and `finally_end` pair by
  `{depth, try_index}`; a `finally_end` only re-raises the exception parked by this `try`
  in this frame.
- **The trace is captured before any unwinding**, EXC set before any allocation of its
  construction, and each address read again after each allocation.
- **Every exception kept by the VM is kept in a `regs` slot** (a root that compaction
  rewrites) or in `last_uncaught_exc_addr`.
- **An exception never crosses a sentinel**: a native that started a nested call receives
  a failure, and it is its call site that raises the exception again.
- **An exception raised outside the loop** (native, actor engine) leaves the CPU
  `FAULTED` with `last_uncaught_exc_addr`; every instruction that calls such code goes
  through `RERAISE_UNCAUGHT_OR_END` to raise it again in the VM.

## 9.13 Testing

| Test | What it covers |
|---|---|
| `tests/test_vm_exceptions.c` | static table in words, unwinding through the C call stack, EXC, `finally` with the parked exception, the VM's standard exceptions (division by zero, index out of bounds, null object) |
| `tests/vm/lang/programs/18_exceptions.kq` | raise, division by zero |
| `20_exception_cause.kq` | automatic chaining of `cause`, `Caused by:` printing |
| `137_cross_frame_try_end.kq` | raise after a `try` that ended normally, caught by a `try` of a calling frame |
| `188_multi_catch_stale_entry.kq` | sibling clauses, `try` nested at the head of another |
| `194_finally_parked_exception_gc.kq` | exception parked during a `finally` that allocates |
| `199_exception_stack_trace_access.kq` | stack trace read from the program |
| `205_exception_stale_try_entry.kq` | frame left with an open `try`, then 100 exits of this kind |
| `220_exception_jump_out_of_try.kq` | `break`, `continue`, `return` out of a `try` (body, `catch`, `else`, two levels, `finally`) |
| `219_exception_nested_try_finally.kq` | nested `try` statements: clause order, inner `finally` run once, two `finally` blocks crossed (same frame and call), `try` in a parked `finally`, raise that replaces the exception in transit, `return` from a `finally` |

The conformance programs also run under `bin/kqvm_gcstress` and `bin/kqvm_compactstress`
([19](19-tests.md)): that is where a badly rooted exception shows.
