# 18. Debugger `kqvm-dbg`

> **In short.** `kqvm-dbg` is the VM compiled with a DAP (Debug Adapter Protocol) server: it
> reads the requests of a client (`koloq dbg`, VS Code) on stdin/stdout and runs the
> program in the same process. It handles breakpoints (line, function, condition, logging,
> exception, data), stepping, pause, variables, memory, and each actor as a DAP thread. The
> production `kqvm` comes from the same sources and contains none of it.

| | |
|---|---|
| **Code** | `include/kqvm/debug.h` (hooks), `src/core/debug.c`, `include/kqvm/dap.h`, `src/debug/dap_server.c`, `src/debug/dap_json.c`, `src/main.c` (DAP mode), `src/core/cpu.c` (`NEXT`, `kqvm_vm_raise`, `kqvm_vm_will_catch`, `kqvm_vm_load_typed`), `Makefile` (`bin/kqvm`, `bin/kqvm-dbg`), `tools/check_release_seams.sh`, `tools/strip_debug_seams.sh` |
| **Prerequisites** | [05 Execution](05-execution.md), [06 Calls](06-calls.md), [09 Exceptions](09-exceptions.md), [11 Garbage collector](11-garbage-collector.md), [12 Compaction](12-compaction.md), [15 Actors](15-actors.md) |

---

## 18.1 Principle: one source, two binaries

`bin/kqvm-dbg` is built from the same files as `bin/kqvm`, with `-DKQVM_ENABLE_DEBUG=1`. The
server is entirely under `#if KQVM_ENABLE_DEBUG`. The VM core knows the debugger only
through four **hooks** (`debug.h`):

| Hook | Where | Used for |
|---|---|---|
| `KQVM_DEBUG_HOOK(cpu)` | the `NEXT()` macro of `kqvm_vm_run`, before each word is read | stops, steps, pause: stores `base`, `fn` and `pc` in `kqvm_vm_t`, calls the server, reads them back on return; leaves `kqvm_vm_run` if the CPU must stop |
| `KQVM_MEM_ACCESS_HOOK(mem, addr, size, w)` | the VM's typed reads (`kqvm_vm_load_typed`: globals, fields, elements); push and pop on the natives stack (`kqvm_stack_push`, `kqvm_stack_pop`, `memory.h`) | data breakpoints |
| `KQVM_DEBUG_EXCEPTION_HOOK(cpu, exc, word, caught)` | `kqvm_vm_raise`, at every raise | exception breakpoints |
| `KQVM_DEBUG_ACTOR_SPAWN_HOOK(cpu)` | creation of an actor (`actor.c`) | `thread` `started` event |

In `kqvm`, they are `((void)0)`. In `kqvm-dbg`, `src/core/debug.c` does only one test
(`kqvm_dap_active`) as long as no session is attached: `kqvm-dbg` without `--dap-server` is an
ordinary VM.

```mermaid
flowchart LR
    subgraph VM ["VM core"]
        L["NEXT() of kqvm_vm_run"]
        M["typed reads,<br/>natives stack"]
        X["kqvm_vm_raise"]
        S["actor creation"]
        G["GC roots, pinning"]
    end
    subgraph D ["src/core/debug.c"]
        T{"kqvm_dap_active?"}
    end
    SRV["src/debug/dap_server.c"]
    L -->|"KQVM_DEBUG_HOOK"| T
    M -->|"KQVM_MEM_ACCESS_HOOK<br/>if kqvm_debug_mem_watch"| T
    X -->|"KQVM_DEBUG_EXCEPTION_HOOK"| T
    S -->|"KQVM_DEBUG_ACTOR_SPAWN_HOOK"| T
    G -->|"kqvm_debug_gc_pins"| T
    T -->|yes| SRV
```

The collector and the compactor have a fifth point of contact, which is not a macro: under
`#if KQVM_ENABLE_DEBUG`, they ask `kqvm_debug_gc_pins` for the objects the debugger watches
(18.10).

## 18.2 Launch

`kqvm-dbg --dap-server [program.kqx]`: the program comes from the `launch` request; the
argument is only a default value. A relative path is resolved against the request's `cwd`,
otherwise against the current directory; `args` becomes `os.args()`.

`vm/build/build.sh` installs `kqvm-dbg` and a launcher `koloq-dap`
(`exec kqvm-dbg --dap-server "$@"`), the executable that `koloq dbg --vm c99` launches.

The body of the program is `kqvm_main`, wrapped by a `main` which, in DAP mode, calls
`kqvm_dap_program_finished(code)` whatever the outcome: normal end, fault, loading failure.

```mermaid
sequenceDiagram
    participant C as DAP client
    participant R as request thread
    participant V as main thread (kqvm_main)
    C->>R: initialize
    R-->>C: capabilities
    C->>R: launch
    R->>V: kqvm_dap_wait_launch returns the program
    V->>V: loading, kqvm_dap_attach
    V-->>C: launch response, process, initialized
    C->>R: setBreakpoints, setExceptionBreakpoints…
    C->>R: configurationDone
    R->>V: kqvm_dap_wait_configuration_done returns
    V->>V: execution
    V-->>C: stopped, output, thread…
    V-->>C: exited, terminated
    C->>R: disconnect
```

## 18.3 Architecture: three threads

```mermaid
flowchart LR
    C(["DAP client"])
    subgraph P ["kqvm-dbg process"]
        RQ["request thread<br/>kqvm_dap_request_loop"]
        VM["main thread: the VM<br/>(and the actor workers)"]
        RL["relay thread<br/>kqvm_dap_relay_loop"]
        S[("g_dap state<br/>mx, cv, resume_cv")]
    end
    C -->|"original stdin"| RQ
    RQ -->|"responses"| C
    VM -->|"stopped, thread, exited"| C
    RL -->|"output"| C
    RQ <--> S
    VM <--> S
    VM -->|"stdout, stderr (pipes)"| RL
```

- **Streams.** `kqvm_dap_start` keeps duplicates of stdin and stdout for the protocol,
  private to the process (a child process of the program does not inherit them). The
  program reads the null device and writes into two pipes (stdout line-buffered, stderr
  unbuffered). Everything goes through the PAL (`pal_fd_*`).
- **Request thread.** Answers at once, even while the program runs. It passes `launch` to
  the main thread; a second `launch` is refused; unknown command: `Unknown command: X`.
- **Main thread.** Loads the program, `kqvm_dap_attach`, answers the `launch` (then
  `process` and `initialized`), waits for `configurationDone`, runs.
- **Relay thread.** Reads the pipes with `poll`, sends `output` events, and holds back a
  UTF-8 sequence cut between two reads.
- **Writing.** `write_mx` serializes messages and `seq`. The JSON escapes every non-ASCII
  character as `\uXXXX`: a client that counts in characters counts right.

**End.** `kqvm_dap_program_finished` relays the remaining output, sends `exited` (with the
code) and `terminated`, then waits for `disconnect`. A `disconnect`, or the closing of the
channel, while the program runs ends the process: the debuggee is the process itself.

## 18.4 Breakpoints and stop on entry

- **`initialized` is sent after loading** (`kqvm_dap_launch_result`): a breakpoint set in
  response is resolved at once.
- **Everything is in words.** The line table of the DEBUG section, breakpoints, frames,
  `pc` and `instructionPointerReference` are **word indices** into TEXT. `kqvm_dap_attach`
  records, from the program's function table (`vm->prog->fns`), the start and end of each
  function (`g_dap.fns`, sorted by first word) and the size of TEXT (the end of the last
  function).
- **`bp_mark[word]`** counts the breakpoints per word of TEXT. The VM reads it without a
  lock, the request thread writes it under `mx`. The hook runs **before** the instruction
  pointed at: resuming executes it, so a breakpoint does not fire again in place. The
  current position of a CPU is `fn->start + (pc - fn->code)` (`kqvm_dap_cur_offset`).
- **Where a file is** (`kqvm_dap_resolved_path`): the DEBUG section names each file by its
  path from the source root of its package, and by that package. `launch` receives
  `sourceRoots` (package → directory, what `koloq run --print --json` gives as
  `source_roots`): a relative path is resolved against the root of its package, otherwise
  against the program's directory, the first that exists; once per file. Frames,
  `breakpoint` events and `loadedSources` give this path.
- **Resolving a line**: a file found this way is compared by its resolved path (`/` and `\`
  equal) -- two files of the same name, in two modules or two packages, are not confused;
  a file not found is compared by the same path, the same base name, or the same path
  resolved against the program's directory. First word of the line, otherwise of the next
  line that has code; the response gives the line retained. Nothing after:
  `No code at line N in P`.
- **A function has no prologue**: the line entry of its declaration and that of its first
  instruction share its first word. A stop on that word, for a breakpoint set on the
  declaration line, shows that line (`kqvm_dap_declaration_line`).
- **`stopOnEntry`** stops on the first word of the entry function
  (`vm->prog->fns[vm->prog->entry]`). `configurationDone` is then acknowledged only after
  this `stopped` is sent (5 s at most): a `continue` sent right after the handshake does
  resume something.
- **The program's standard input**: the protocol keeps the adapter's input, the program
  reads the null device. `launch` can give it `stdin` (a text) or `stdinFile` (a file,
  relative to `cwd` like `program`), not both: a pipe takes descriptor 0, a detached thread
  writes the bytes into it then closes it (`kqvm_dap_feed_stdin`); an input larger than the
  pipe buffer does not block the adapter, and the program sees the end of its input. The
  write end is not inherited by child processes. Sessions
  `tests/dap/sessions/test_dap_session__test_stdin_*`.

The debugger sees only the program's code: a function whose module is not the program
(`fn->module != vm->prog`) has no position (`kqvm_dap_cur_offset`); no stop, no step, no
frame in the code of a `.kqd` library ([17](17-libraries.md)).

At each instruction, `kqvm_dap_instruction` decides in this order:

```mermaid
flowchart TB
    A{"program stopped<br/>by another CPU?"} -->|yes| PK["kqvm_dap_park:<br/>waits for resumption"]
    A -->|no| W
    PK --> W{"watch hit<br/>by this CPU?"}
    W -->|yes| S1(["stopped: data breakpoint"])
    W -->|no| Q{"breakpoint, entry,<br/>step or pause pending?"}
    Q -->|no| RUN(["executes the instruction"])
    Q -->|yes| E{"entry of main<br/>expected?"}
    E -->|yes| S2(["stopped: entry"])
    E -->|no| B{"bp_mark at this word<br/>and stop decision (18.8)?"}
    B -->|yes| S3(["stopped: breakpoint<br/>or function breakpoint"])
    B -->|no| P{"pause requested?"}
    P -->|yes| S4(["stopped: pause"])
    P -->|no| ST{"step of this CPU done?"}
    ST -->|yes| S5(["stopped: step"])
    ST -->|no| RUN
```

## 18.5 Stack

`kqvm_dap_walk` reads the frames in the VM of the CPU being viewed ([06](06-calls.md)), up
to 50:

```
 frame 0   vm->fn, vm->base, word = current position (stored by KQVM_DEBUG_HOOK)
 frame 1   vm->calls[depth - 1]: fn, base, word = ret_pc - 1 (the word of the call)
 frame 2   vm->calls[depth - 2]: …
```

A caller is shown on the word of its **call** (`ret_pc - 1`): the result of a call arrives
in its slot, and the next word may belong to the next line. The walk stops on an entry
whose return is the sentinel word (the root of an actor message or of a nested call), on a
function that is not the program's (a library) or on a return outside its function. A
frame gives the demangled name, `pc`, `instructionPointerReference` (the word, in
hexadecimal) and the line, kept only if the entry that covers the word is in the same
function. An actor between two messages has no frame: `stackTrace` returns a dummy frame
`Actor.receive() [Waiting for message]`.

## 18.6 Stepping and pause

```mermaid
stateDiagram-v2
    [*] --> Waiting: launch
    Waiting --> Running: configurationDone
    Waiting --> Stopped: stopOnEntry
    Running --> Stopped: breakpoint, exception,<br/>data, pause
    Stopped --> Running: continue
    Stopped --> Step: next, stepIn, stepOut
    Step --> Stopped: position reached<br/>or another stop on the way
    Running --> Finished: end of the program
    Stopped --> Finished: terminate, disconnect
    Finished --> [*]
```

A step is acknowledged at once; the stop arrives as an event (`reason: step`). It stops
only on an instruction that has a source position, never before the body of a function:
the words that precede the first word of a line other than the declaration
(`kqvm_dap_function_body`) do not count.

| Step | Stops when… |
|---|---|
| `stepIn` | the position (file, line) has changed |
| `next` | the position has changed, at equal or lower depth |
| `stepOut` | the depth has decreased |

The depth (`kqvm_dap_depth`) is `vm->depth`, the height of the VM's call stack: from its
first word, a callee is in its own frame.

**Instruction step** (`granularity: "instruction"`, announced by
`supportsSteppingGranularity`; the *Disassembly* view of VS Code asks for it): the same
table, but at the next executed instruction, whatever its line, without the function-body
rule. `next` steps over a call, `stepIn` enters the callee, `stepOut` returns to the
instruction that follows the call. A breakpoint met keeps priority. The CPU of a step
requested on another thread than the stopped one is parked **before** its current
instruction: its first encounter with the hook does not count (`step_skip_first`).

**Pause.** The program stops at its next instruction, whatever the actor. If nothing runs
(everything waits), no hook is reached: after **200 ms** the request thread declares the
stop itself, and any CPU that wakes up parks.

## 18.7 Variables and evaluation

`frameId = actor × 1000 + index`; `variablesReference = frame × 1000 + scope`: `Locals`
(1), `Globals` (2, without the names starting with `__`), `Registers` (3, top frame only:
the slots `r0` to `r<frame_size - 1>` of the current frame, `empty`, `(payload)` or their
value, then `EXC`), and for an actor `Actor State`, `Current Message`, `Mailbox` (4, 5, 6).
Expandable values receive references starting at 2,000,000,000 (`KQVM_DAP_VAR_BASE`),
**valid until resumption**.

**Locals.** The function table gives, for each parameter then each local, its name, its
type, its first slot and its live range in words (`kqvm_local_t`). A local appears only if
the frame's word is in `[start, end)`; an empty name, or one starting with `$` or `__`, is
hidden, and what follows a `#` is removed. Its value is read in the frame's window
(`kqvm_dap_local_place`): the 8-byte value of slot `base + slot` for a scalar or a
reference, the payload that follows the tag slot for a composite by value; a `float32`,
stored as a `double` in the slot, is converted back in the slot's `aux` field to be read on
4 bytes. A local (not a parameter) whose range starts on the current line is `n/a`: a stop
is always on the first word of a line, before the write.

**Display** in Koloq terms: `"text"`, `true`, `'z'`, `2.5` (the shortest form that reads
back), `array<int32> [3]`, `Point`, `Counter (0x148)`, `nil`. An `address` that is the
start of a live instance is shown as that instance. A heap value carries a
`memoryReference`.

**`evaluate`** reads the memory of the stopped program and **never calls the VM**:
literals, variables (in a method, a field is read without `self.`), `.field`, `[i]`,
`.len()`, `len(x)`, arithmetic, bitwise, comparison and logical operators
(`and`/`or`/`not`, `&&`/`||`/`!`). An error answers with success: `result` = `Error: …`,
`type` = `error`.

## 18.8 Advanced breakpoints, exceptions, memory

```mermaid
flowchart LR
    H["hit_count + 1"] --> HC{"hitCondition absent<br/>or satisfied?"}
    HC -->|no| X([no stop])
    HC -->|yes| CO{"condition absent or true?<br/>(error = false)"}
    CO -->|no| X
    CO -->|yes| LG{"logMessage?"}
    LG -->|yes| OUT(["console output<br/>without stopping"])
    LG -->|no| STOP(["stop"])
```

Hit conditions: `N`, `== N`, `>= N`, `> N`, `<= N`, `< N`, `!= N`, `% N`, `% N == R`. A
logpoint replaces each `{expr}` with its value (`<expr: error>` on failure). A **function
breakpoint** looks up a demangled (`Counter@hit`) or compiled name and stops on the first
line of the body, where the parameters are readable.

**Exceptions**, stopped at the raise, stack intact:

| Filter | Stops on… |
|---|---|
| `all` | any raise in the program's code |
| `uncaught` | a raise on the main thread that no user handler will catch |
| `actor_panic` | the same in an actor, before `onError` and supervision |

`kqvm_vm_raise` calls the hook with the answer of `kqvm_vm_will_catch`: the same search in
the `try` tables as the raise, frame by frame in `vm->calls`, without unwinding anything,
stopped at the root of a message or of a nested call ([09](09-exceptions.md)). The generic
catch that covers the body of the entry function (the report of the uncaught exception)
does not count. Re-raising an exception parked during a `finally` passes `exc = 0` to the
hook: it is reported only at its raise. A raise in a library's code is not reported.

**Memory.** `readMemory` reads the globals and the memory of the stopped CPU, in base64,
the rest counted in `unreadableBytes`. `disassemble` takes the address as a word index,
finds the function that contains it, walks it from its first word instruction by
instruction (an `iAx` extension word counts with its own: `calln`, `getfx`, `setfx`,
`sgetfx`, `ssetfx`, `getrange`, `setrange`, `str_slice`, `mget`), shifts by
`instructionOffset` instructions, **in both directions** and from one function to the next
or the previous one, and gives for each instruction its typed name, its operands, its words
and its line. It **always** returns `instructionCount` instructions: a position outside the
code (before the first word, after the last) is an invalid instruction, `address: "-1"`,
`presentationHint: "invalid"`, which VS Code ignores. The *Disassembly* view asks for the
code around the current instruction (negative `instructionOffset`) and places it by this
index.

## 18.9 Actors

An actor is a thread: `threadId = id`, the program being actor #1 (`Actor #1 [main]`) and
created actors starting at 2 (the `dataId` of a data breakpoint carries the same id). An
actor value is displayed as `nil` (0), `main` (1) or `actor #n`; the sender of a message
without an actor, `nil (System / Timer)`. Name: `Actor #2 [Worker] (STATE)`, where `Worker`
is the actor's registered name, otherwise its class, and the state one of `SUSPENDED`,
`RUNNING`, `WAITING_REPLY`, `WAITING_MESSAGE`, `RUNNABLE`, `RESTARTING`, `CRASHED`,
followed by `, N msgs` if the mailbox is not empty. `thread` events: `started` before the
first instruction, `exited` before the actor registry is destroyed.

**Stopping everyone.** There is no global synchronization point (each actor collects on
its own): the stop goes through the per-instruction hook.

```mermaid
sequenceDiagram
    participant A as CPU actor A
    participant S as g_dap
    participant B as CPU actor B
    participant R as request thread
    A->>S: stop: stopped = 1, stop_cpu = A
    A-->>R: stopped event
    B->>S: hook: stopped, B ≠ stop_cpu
    Note over B: kqvm_dap_park
    R->>S: continue: stopped = 0, broadcast resume_cv
    S-->>A: resumes
    S-->>B: resumes
```

A CPU blocked elsewhere (waiting for a reply, blocking call, between two messages) executes
nothing: it is already stopped, and parks if it wakes up. Two simultaneous stops are
reported one after the other. **A step belongs to the requested thread**: the others run
until it ends, then stop with it.

**`terminateThreads`** calls `kqvm_actor_terminate`, the function that also ends an actor
stopped by `self.stop()` ([15.19](15-actors.md#1519-stopping-an-actor)). The actor goes to
`KQVM_ACTOR_STOPPED` and every message it receives afterwards fails (the waiting caller
receives an `ActorException`). If it is executing a message, its thread abandons it before
its next instruction (`KQVM_STATUS_TERMINATED`, without `onError` or supervision). Thread 1
is refused: `terminate` stops the program.

## 18.10 Data breakpoints

`KQVM_MEM_ACCESS_HOOK` calls the server only if `kqvm_debug_mem_watch` is set (as long as a
watch exists), and without a lock outside `[watch_lo, watch_hi)`. The VM's typed reads go
through it; writes are seen by comparing the bytes (below). It receives the heap, not the
CPU: the VM has no thread-local storage. A hit access is recorded for its heap; **the CPU
that owns this heap** stops before its next instruction, on a source line
(`reason: data breakpoint`, `hitBreakpointIds`).

`dataBreakpointInfo` resolves what `evaluate` reads, the child of an expanded value, or an
address (`asAddress`, `bytes`). The `dataId` carries what is needed to find the target:

```
0xADDRESS : size : actor (-1 = global) : frame base : first word of the function : array : index
```

| Case | Handling |
|---|---|
| Write (instruction, native, block copy) | before each instruction, the owning CPU compares the bytes with their last value (`snapshot`) |
| Local | bound to its frame: the function (its first word) and the address of the base of its window; frame returned (absent from the stack for `kqvm_dap_frame_alive`): end, `breakpoint` `changed` event |
| Array element | follows (array, index) when the array grows; ends if it becomes too short |
| Heap object | pinned (below) |

**Pinning.** The watched address lives on the client side: the heap must neither free nor
move it. `setDataBreakpoints` retains the block that contains the target (`pin`), and
`kqvm_debug_gc_pins` returns these blocks plus the array header of each element watch. The
collection makes them roots ([11.4](11-garbage-collector.md#114-marking)), compaction pins them
([12.3](12-compaction.md#123-pinning)). A `memoryReference` sent for an unwatched object becomes
wrong if the object is moved.

Limits: a read by a native is not seen; a write to a global is attributed to the first CPU
that notices it.

## 18.11 Production `kqvm`: identical, proven

`tools/check_release_seams.sh` builds `bin/kqvm` from two copies of the tree, one stripped
of the hook calls by `tools/strip_debug_seams.sh`, and requires two **byte-identical**
binaries. The build is deterministic: any difference would be real. The stripping script
removes each line made of a call alone; it fails if it removes nothing or if a call remains
outside a `#define` line. The call to `KQVM_DEBUG_HOOK` is in the definition of the `NEXT()`
macro of `cpu.c`: the script leaves it in place, so the comparison covers only the other
hooks; in `kqvm`, this one is `((void)0)` like the others.

```mermaid
flowchart LR
    T["vm tree"] --> A["“with” copy"]
    T --> B["“none” copy"]
    B --> ST["strip_debug_seams.sh:<br/>removes each hook call line"]
    A --> MA["make bin/kqvm"]
    ST --> MB["make bin/kqvm"]
    MA --> CMP{"cmp: identical?"}
    MB --> CMP
    CMP -->|yes| OK(["identical"])
    CMP -->|no| KO(["DIFFERS, code 1"])
```

## 18.12 Invariants to preserve

- All debugger code is under `#if KQVM_ENABLE_DEBUG` or behind a hook. A new hook is
  `((void)0)` without the debugger **and** is added to the `hooks` regular expression of
  `tools/strip_debug_seams.sh`. A hook call fits on a line of its own: that is what the
  script can remove.
- The request thread reads a CPU only while the program is stopped, under `mx`, through
  `view_cpu`, and never executes VM code. What it reads of the frames (`vm->fn`, `vm->pc`,
  `vm->base`, `vm->calls`) is up to date because `KQVM_DEBUG_HOOK` stores them before
  stopping; a new stop point outside `NEXT()` must do the same.
- Without a breakpoint, step, pause or watch, the per-instruction hook remains a single
  test.
- A reference sent to the client dies at resumption; an address it keeps longer (a watch)
  must go through `kqvm_debug_gc_pins`.
- Every path that executes instructions goes through `NEXT()`, hence through
  `KQVM_DEBUG_HOOK`, otherwise it escapes the stop of everyone.

## 18.13 DAP conformance bench

`tests/dap/` drives `kqvm-dbg --dap-server` like a real client: the Koloq launcher
`toolchain/tests/dap/dap_session.kq` replays the 62 frozen sessions of
`tests/dap/sessions/` (JSON Lines: requests sent, responses expected by `request_seq`,
events and outputs expected by their name, values captured then reinjected), and checks
responses and events **by their content, never by their order of arrival**
(`tests/dap/run_dap_sessions.sh`). The sessions are recordings of `kqvm-dbg`, generalized
where two runs differ (a value that varies is `<any>`, a reused reference is captured). The
programs (`tests/dap/programs/`) are compiled once per run. `bin/kqvm-dbg` is required
(`make`). This bench and `check_release_seams.sh` are steps 3 and 4 of
`tests/run_verification.sh`; `--quick` runs only the bench
([19.6](19-tests.md#196-the-gate-testsrun_verificationsh)).
