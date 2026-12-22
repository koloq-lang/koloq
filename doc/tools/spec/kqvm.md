| `KQVM_RESOURCE_HOST` | a directory: the VM's own host of the package resources -- `resources` (and through it `datetime`, `locale`, `i18n`, `appdata`) reads `<dir>/<package>/<rel>` as the host of an embedder serves a package's files; `resources.path`, `package_dir` and `roots` then raise `ResourceException`, and the time zones come from `<dir>/datetime/tzdata.dat`, never from the system. An embedder attaches its own host instead (`include/kqvm/resource_host.h`, `kqvm_resource_host_attach`) |
# `kqvm`: command line, environment, exit statuses and the debug adapter

**Status: written.**

`kqvm` is the Koloq virtual machine: it loads an executable (`.kqx`), the dynamic libraries
(`.kqd`) it was linked with, and runs it. This document defines its command line, the
environment variables it reads, what it prints when a program cannot be loaded or ends
badly, its exit statuses, and the debug adapter `kqvm-dbg`. What the program computes is the
language specification's subject; the binary formats are in [`doc/format`](../../format/).

The implementation is the C virtual machine: `vm/src/main.c`, the loader
(`src/core/program.c`, `src/core/loader.c`), the load-time verifier (`src/core/verify.c`),
the dynamic libraries (`src/core/dynlib*.c`) and, for `kqvm-dbg`, `src/debug/`. Tests: the
sweeps (`koloq-sweep`: `tests/vm/cases`, `tests/vm/lang`, `tests/lang`), the C tests
(`vm/tests`, `make test`) and the frozen DAP sessions (`tests/dap/sessions`).

## 1. Command line

```
kqvm [options] [--] <program.kqx> [arguments…]
kqvm --layouts <program.kqx>
kqvm --descriptor-keys | --check-descriptor <file>… | --check-runtime-config <file>…
kqvm --abi | --accepts-abi <identity> | --version | --help
```

1. The VM's options come before the program. **Everything after the program is the
   program's** (`os.args()`), options of the VM's own name included: `kqvm app.kqx
   --heap-size 8M` gives `--heap-size` and `8M` to the program. A single `--` right after
   the program is dropped. *(tested by `vm/argv_no_args` and the `argv_*` cases of
   `tests/vm/cases`)*
2. A program whose path starts with a dash follows a literal `--`. Any other argument that
   starts with a dash before the program is an option: an option `kqvm` does not have is
   refused (`kqvm: unknown option --hepa-size`, status 1), never taken for a program.
   *(tested by `vm/vm_option_unknown`)*
3. A size is a number of bytes, or a number followed by `k`, `m` or `g` (either case) and
   an optional `b`: `64M`, `512k`, `1G`. A size that is not one is refused with status 1.
   *(tested by `vm/vm_option_malformed_heap_size`, `vm/heap_malformed_variable`)*

| Option | Default | Meaning |
|---|---|---|
| `--heap-size SIZE` | `KOLOQ_VM_HEAP_SIZE`, else the size the program declares (`kqc --heap-size`), else 1 MiB | the heap of the program's actor, and of each actor unless its descriptor says otherwise; a size given by the option or the variable is the heap, smaller than the declared one too |
| `--stack-size SIZE` | `KOLOQ_VM_STACK_SIZE`, else 1 MiB | the call stack of each actor; the size the program declares is a minimum |
| `--workers N` | the runtime configuration, else one per core | the threads that run actors; `N` at least 1 |
| `--deterministic` | — | run in the **deterministic mode** (§8): one worker in each pool, and what the run draws drawn from a seed; `--workers` above 1 is refused |
| `--seed N` | drawn, and printed on standard error | the seed of the deterministic mode, a decimal number from 0 to 2^64 − 1; refused without `--deterministic` |
| `--faults SPEC` | — | the faults the deterministic mode injects (§8), `name=probability` comma-separated among `drop`, `full`, `reorder`, `delay` and `kill` -- `delay=P:MS` gives the delay, 10 ms by default (`drop=0.01,delay=0.1:50`); refused without `--deterministic` |
| `--schedule-log FILE` | — | the deterministic mode's decisions, one line each (§8); refused without `--deterministic` |
| `--host` | — | the program runs in a host, whose agent watches its actors: an actor that nobody supervises, or whose restart budget is spent, stops alone, at once -- no `onStop`, `[restart] policy = "always"` does not bring it back, its watchers are told it failed (`GoneReason.FAILED`), what waits in its mailbox fails with `ActorStoppedException`, and `kqvm: actor <n> stopped: <what>` is written on standard error --; the program goes on. Without it, such an error is fatal (`KQVM-E305`, §6.4) |
| `--node NAME` | — | with `--host`: the node's identity, which the handshakes of its links give (`net.link`, guide 141); 255 bytes at most. Without it, `net.link` makes no link |
| `-l DIR`, `--lib-dir DIR` (repeatable, at most 256) | `KOLOQ_LIB_DIR`, else `./lib` | where the `.kqd` libraries are searched, in order, after the program's own directory; the `-l` directories replace `KOLOQ_LIB_DIR` |
| `--dynlib-size SIZE` | 1 MiB | the region that holds the globals of the dynamic libraries; `0` allows none |
| `--frozen-size SIZE` | 64 MiB | the frozen region: the values frozen once and read in place by every actor; reserved, its pages taken as values are frozen; a freeze past it raises `FrozenException`; `0` allows none |
| `--frozen-remote-share P` | 25 | the share of the frozen region, in percent (0 to 100), that the values frozen again for messages from other nodes may hold while they live; a message whose frozen value finds no room in it is refused, and its caller gets `FrozenException` |
| `--remote-timeout DURATION` | 30s | how long an `await` of an actor of another node waits when nothing else bounds it (language 11.8.6): a duration as `runtime.toml` writes one (`500ms`, `30s`, `2m`), from 1 ms to 2^31−1 ms; it takes priority over `[runtime].remote_timeout`. `0`, a number without a unit and what is no duration are refused: `kqvm: invalid --remote-timeout value (a duration from 1ms, e.g. 30s)`, status 1 |
| `--limit CLASSES` | — | run a **limited program** (§7): its root and every actor it creates are refused the natives of the classes named, comma-separated, among `system`, `process` and `service` (`--limit system,process`); another word is refused before the program runs |
| `--type-table N` \| `max` | `max` (1 048 576 entries) | the entries of the program's type table, which its libraries share |
| `--dynlib-allow LIST` | `KOLOQ_DYNLIB_ALLOWLIST`, else no restriction | the dynamic libraries a program may load, comma-separated names; a list of commas and blanks only denies all |
| `--layouts` | — | load the program and print the layouts of its classes, structs and enums (`tests/frozen/layouts.txt` is written with it), without running it |
| `--descriptor-keys` | — | print the keys the VM reads in an actor descriptor and in `runtime.toml`, one line a key with what it accepts (`descriptor mailbox.limit int min=1 max=2147483647`, `descriptor actor.call_wait_timeout_ms renamed call_wait_timeout`, `runtime-config runtime.pools.* pools max=32 name=[A-Za-z0-9_-]{1,64}`), and exit 0 |
| `--check-descriptor FILE…` | — | read each actor descriptor as a `spawn` reads it and print, one line each, `ok` or the VM's message; exit 1 when any is refused, else 0 |
| `--check-runtime-config FILE…` | — | read each file as `KOLOQ_RUNTIME_CONFIG` is read at start and print, one line each, `ok` or the VM's message; exit 1 when any is refused, else 0 |
| `--abi` | — | print the ABI identity a binary must carry to run on this VM (`1.0.0-beta.6+f8`), and exit 0 |
| `--accepts-abi IDENTITY` | — | exit 0 when a binary of that identity runs on this VM, 1 otherwise (`build/build.sh` asks it) |
| `--version` | — | print `kqvm <version>` (`kqvm 1.0.0-beta.6+b28.dev (build 28, dev)`), and exit 0 |
| `-h`, `--help` | — | print the usage and each option on standard output, and exit 0 *(tested by `vm/vm_option_help`)* |

*(the sizes by `vm/heap_flag`, `vm/heap_variable`, `vm/heap_declared`,
`vm/heap_declared_under_a_larger_flag`, `vm/heap_given_under_the_declared_flag`, `vm/heap_the_machine_cannot_reserve`,
`vm/heap_given_under_the_declared_variable`;
`--workers` by `vm/vm_option_malformed_workers`; `--deterministic` and `--seed` by the
`deterministic_*` cases of `tests/vm/cases`; `--host` by `vm/actor_host_failure`; `--node` by `modules/net.link/two_nodes` and `tls_nodes`; `--type-table` by
`vm/vm_option_malformed_type_table`; `--abi` and `--accepts-abi` by
`vm/abi_other_revision_refused` and `build/build.sh`; `--layouts` by the gate's
`check_layouts.sh`; `--descriptor-keys`, `--check-descriptor` and `--check-runtime-config` by the
gate's `tests/runtime_schema/check_runtime_schema.sh`)*

Without a program, `kqvm` prints its usage on standard error and exits with status 2.

## 2. Environment

| Variable | Meaning |
|---|---|
| `KOLOQ_VM_HEAP_SIZE`, `KOLOQ_VM_STACK_SIZE` | the sizes of §1 when no option gives them; a value that is not a size is refused (`kqvm: invalid KOLOQ_VM_HEAP_SIZE value: lots`, status 1), never replaced by the default |
| `KOLOQ_LIB_DIR` | the directories of the `.kqd` libraries when no `-l` is given, separated by `:` (`;` under Windows) |
| `KOLOQ_DYNLIB_ALLOWLIST` | the libraries a program may load, as `--dynlib-allow` (which wins) |
| `KOLOQ_FFI_ALLOWLIST` | the native libraries `lang.ffi` may open, by the name the program gives; unset, all |
| `KOLOQ_RUNTIME_DIR`, `KOLOQ_RUNTIME_CONFIG` | where the actors' descriptors and `runtime.toml` are read ([runtime-config.md](runtime-config.md)) |
| `KQVM_PROFILE_*` | the profiler's switches, which `koloq-prof` sets ([koloq-prof](koloq-prof/README.md)) |
| `KQVM_TRACE_ACTORS`, `KQVM_TRACE_CAST`, `KQVM_TRACE_DYNLIB`, `KQVM_TRACE_FFI`, `KQVM_TRACE_GC`, `KQVM_TRACE_LOAD` | `1`: a trace on standard error of the actors' messages, the casts, the loading of libraries, `lang.ffi`'s refusals, the collections, the loading of the program |
| `KQVM_GC_REPORT`, `KQVM_COMPACT_REPORT`, `KQVM_VERIFY_REPORT` | the cost of the collections, of the compactions, and of the load-time verifier with each violation: `1` for standard error, or a file to append to |
| `KQVM_FROZEN_CYCLE_BYTES` | the bytes of frozen values that, once opened since the last release cycle, begin the next one (1 MiB by default; `0`: a cycle at every full collection). A cycle releases the frozen values no actor holds any more, once every actor alive has run a full collection: it asks those that do not -- an actor at rest runs one as a message, the root runs one while it waits for a reply, a busy CPU after its next young collection |
| `KQVM_LOG_HOST` | `stderr`: the VM's own host of `log`'s entries -- each entry, as the host of an embedder would take it before any formatting, written on standard error as `log host: <level> <epoch_ms> actor <id> <key>=<value>... \| <message>`. An embedder attaches its own host instead (`include/kqvm/log_host.h`, `kqvm_log_host_attach`) |
| `KQVM_STDOUT_LINES` | `1`: standard output written line by line wherever it goes, into a file too (it already is into a pipe or a socket): the log of a service, read while it runs and whole when it is killed (`kqapp install --service` sets it for launchd and Windows; systemd's journal is a socket) |
| `KQVM_FROZEN_REPORT` | `1`: at the end, on standard error, the frozen region's blocks (one per `freeze` that copied), how many a full collection or a copy reached in the current epoch, how many references go from a block to an older one, how many blocks a value in transit between actors still holds (0 at the end), and how many blocks the release cycles gave back |

The `KQVM_*` variables are for the toolchain and its developers: a program's behaviour does
not depend on them, and their output may change between builds.

## 3. What `kqvm` prints

`kqvm` writes nothing of its own on standard output: that is the program's. On standard error:

1. **A program that cannot be loaded**: `kqvm: <path>: <why>` -- `cannot read the file`,
   `not a .kqx file`, `not a file of this format (version 2)`, `not little-endian`,
   `truncated`, `malformed RTTI section`, `malformed TEXT section`, `malformed header or
   metadata section`, `out of memory`; for a binary built for another ABI, `ABI mismatch: the
   file was built for <identity>, this VM is <identity>`. *(tested by
   `vm/abi_other_revision_refused`; the format refusals by the C test `test_vm_loader.c` and
   `tests/fuzz/run_loader_fuzz.sh`)*
2. **Code the load-time verifier refuses**: a line naming the first violation -- the module,
   the function, the word and the rule -- then `kqvm: <path>: code refused by the load-time
   verifier`:

   ```
   kqvm: the program: function 1 (main), word 4: V-N1 native 0xFFFF, which this VM does not have: update the runtime
   kqvm: un.kqx: code refused by the load-time verifier
   ```

   The rules are those of §6.2. *(tested by `vm/unknown_native`, the C test
   `test_vm_loader.c`)*
3. **A dynamic library that cannot be bound**: `kqvm: dl_open '<library>.kqd': <why>` (§6.3),
   or `kqvm: <path>: the initialisation of the library '<library>' failed`.
4. **An uncaught exception** ends the program with its class, its message when it has one,
   and the stack, innermost first, each frame its function and its source place:

   ```
   Koloq VM: Uncaught exception
   Boom
   Stack Trace (5 of 5 frames):
   deep
       unc.kq:11:9 > throw Boom()
   deep
       unc.kq:13:5 > return deep(n - 1)
   …
   main
       unc.kq:17:9 > var x : int32 = deep(2)
   Koloq VM boot
   ```

   *(tested by `compiled/33_uncaught_trace`, the cases of `tests/vm/cases` that end on an
   exception)*
5. **A fault** -- what the program cannot catch: `kqvm: stack overflow at opcode 0x<op> in
   <function> at word <n> -- an endless recursion, or retry with a larger --stack-size`;
   `kqvm: out of heap at opcode … -- retry with a larger --heap-size`; `kqvm: unknown native
   function 0x<id> …`; `kqvm: fault at opcode 0x<op> in <function> at word <n> (<path>)`.
   *(tested by `regression/stack_overflow__an_endless_recursion_is_a_stack_overflow_on_the_c_vm`)*
6. **An actor's failure nobody saw**: `kqvm: fatal actor error (actor <id>): <why>`, and the
   failures of handlers whose futures were never awaited (spec 11.4 rule 3).

## 4. Exit status

| Status | When |
|---|---|
| 0 | the program ended normally; `--version`, `--help`, `--abi`, `--layouts`, `--descriptor-keys`; `--check-descriptor` and `--check-runtime-config` when every file is accepted; `--accepts-abi` of an identity this VM runs |
| `n` | the program called `os.exit(n)`: the process ends at once, from any actor *(tested by `vm/os_exit_from_actor`)* |
| 1 | an uncaught exception, a fault, a fatal actor error or an unawaited failure (§3); a program that cannot be loaded or bound; an option refused (§1); `--accepts-abi` of another identity; `--check-descriptor` or `--check-runtime-config` refusing a file |
| 2 | no program given (the usage); more than 256 `-l` |

## 5. The debug adapter: `kqvm-dbg --dap-server`, `kqvm-dbg --dap-listen`

`kqvm-dbg` is the virtual machine built with the debugger. With `--dap-server` it speaks the
Debug Adapter Protocol on its standard input and output (messages after a
`Content-Length` header); the program's own output reaches the client as `output` events.
The requests it serves: `initialize`, `launch`, `attach` (7), `configurationDone`,
`setBreakpoints` (conditions, hit counts, logpoints), `setFunctionBreakpoints`,
`setExceptionBreakpoints` (`uncaught`, `actor_panic`, `all`), `setDataBreakpoints` and
`dataBreakpointInfo`, `threads`, `stackTrace`, `scopes`, `variables`, `evaluate`, `continue`,
`next`, `stepIn`, `stepOut` (by line, or by instruction), `pause`, `terminateThreads`, `exceptionInfo`,
`loadedSources`, `readMemory`, `disassemble`, `disconnect`, `terminate`. A `source` request
is answered with an error that says where to look (the adapter holds no text of the sources).

1. `launch` takes `program` (the `.kqx`), `args`, `cwd`, `stopOnEntry`, `stdin` or
   `stdinFile`, and `sourceRoots` (where the sources are looked for). A program that cannot
   be loaded fails the `launch` with §3's message. `sourceRoots` maps a package's name to the
   directory of its sources; the key `""` is the directory of the files of no package (a
   program compiled outside one, `kqc primes.kq`, whose `.kqx` is in `output/`). A source's
   relative path is looked for under its root, then in the program's directory; one found
   nowhere keeps the path it was compiled with.
2. **Each actor is a thread** (`Actor #1 [main]`, `Actor #2 [Worker]`, with its state). A
   stop stops every actor; a step belongs to the thread it was asked on, the others run until
   it ends.
3. A frame's scopes are its locals, the actor's state, its current message (its method,
   sender and kind), its mailbox (each waiting message, its method and sender), the globals
   and the frame's slots.
4. **A step into a call to another actor** (`await a.m()`, `async a.m()`, `a.m()`) stops at the
   start of the method that actor runs for it: the function the call names, or, through an
   interface, the next message that actor starts. A call to itself, or to `nil`, is an ordinary
   step.
   A step out of the method an actor runs for a reply call (`async a.m(x) replyto self.k`,
   spec 11.3 rule 7) stops at the start of the caller's method `k` when the message carrying
   that reply runs; a step out of another handler lets the program run on.
5. **Signals** (spec 11.13 rule 10): a step into a line that emits a signal with subscribers
   stops at the start of the first method that receives it, on whichever subscriber runs it
   first; with no subscriber it is a step into the next line. The current message of a
   signal is `SIGNAL (no reply)` with the signal (`TickerApi.ticked`); a waiting one is
   listed `signal TickerApi.ticked to Listener@count from Actor #2 (1 args)`.
6. **A frozen value** (spec 10.6) reads as any other, its fields and elements included, and
   `readMemory` reads the frozen region; an object of it shows `(frozen, 0x…)` after its type
   (`Box (frozen, 0x110010)`). A data breakpoint on it is refused: `dataBreakpointInfo` gives no
   `dataId`, and says `'<name>' is a frozen value: it never changes`.
7. **Attaching to a program that runs**: `kqvm-dbg --dap-listen <address> [options] <program.kqx>
   [arguments]` starts the program at once, with its own standard streams, and listens on
   `<address>`: a local socket's path (`AF_UNIX`, Windows included), or
   `127.0.0.1:<port>`. Any other address is refused (`kqvm-dbg: not a local address: …`,
   status 1): a client on another machine goes through a relay of its own. A client connects
   when it likes and sends `attach` (which takes `sourceRoots`, as `launch`); breakpoints,
   steps, stacks and variables then work as after `launch`. `launch` is refused (`The program
   runs already: attach to it`), and so is `terminate`. `disconnect` detaches the client: its
   breakpoints, data breakpoints, exception filters and step are removed, a stopped program
   resumes, and the program runs on; a connection that closes does the same. **One client at
   a time**: another that connects meanwhile has its first request answered `another client
   is attached`, and its connection closed. When the program ends, a client attached gets
   `exited` and `terminated`, and the socket's file is removed.
8. **A copy that speaks to no one**: `kqvm-dbg --isolated` (with `--dap-listen` or
   `--dap-server`, or alone) runs the program as a copy of an actor, which must change nothing
   outside its process. Its root and every actor it creates have a mask (§7) that refuses:
   - the natives of the class `system` (the console, files, the network, processes, the
     environment), but those that only read: a file opened to read, read and closed; whether
     a path exists, its metadata, a directory's entries; the arguments and the environment
     read; what the machine says of itself; and the console's output (`print`, `println`,
     `eprint`, `eprintln`, `flush`), whose streams are the debugger's. The standard input
     stays refused;
   - of the class `process`, those that leave the process: `os.exit`, the dynamic libraries,
     the FFI, the links between nodes. The process's globals, the collector and the actors'
     administration stay the copy's own;
   - `io.file.open` in any mode but reading: it is the one native for reading and writing,
     and an open to write empties the file at once;
   - **a message to an actor of another process** (a proxy): nothing is sent; one without a
     reply is dropped and counted, one that waits for its reply (`await`, `async`) raises
     `CapabilityException` (`the message to <identity> is intercepted: the copy is isolated`).

   A refusal raises `CapabilityException`, and the client is told by an `output` event of the
   category `console`: `native 0x0A03 (fs) refused: the copy is isolated`, `message to
   <identity> intercepted`; without a client, on standard error after `kqvm-dbg: `. The actors of
   the process speak to each other as usual.
9. **A pause while a thread runs native code.** A pause stops the program at the next
   instruction any actor runs; when none reaches one within 200 ms -- every actor waiting, or
   one inside a native that computes or a C function called through `lang.ffi` -- the stop
   is declared (`stopped`, `pause`, on thread 1). A thread that waits (a reply, a blocking
   native, a message) shows where it is. One that still runs native code is shown `(RUNNING)`
   in `threads`; until it reaches an instruction, where it parks, every request that reads it
   -- `stackTrace`, `scopes`, `variables`, `evaluate`, `next`, `stepIn`, `stepOut` -- answers
   `This thread runs native code: no frame until it reaches an instruction`. A thread's frames
   are never read while its thread writes them.

*(tested by the frozen sessions `tests/dap/sessions`, 80, which `tests/dap/run_dap_sessions.sh`
plays against `kqvm-dbg --dap-server`, `attach` against `kqvm-dbg --dap-listen`, `isolated` with
`--isolated`, a pause inside native code by `long_native` and `ffi_sleep`; a message
intercepted by `test_vm_remote`; the signals by
`test_dap_signals__*`, a step into a call by `test_dap_actors__test_step_into_an_awaited_call`,
`…_through_an_actor_interface`, a step out of a reply call's handler by
`test_dap_actors__test_step_out_of_a_reply_call`, a frozen value by
`test_dap_variables__test_frozen_values`)*

## 6. Refusals and fatal errors: their codes

Each refusal of §3 carries a stable code `KQVM-Ennn`, written before its message as the
compiler writes its own (`KQC-E…`, guide appendix I): `kqvm: <file>: error[KQVM-E001]: cannot
read the file`. The codes are grouped: `KQVM-E0xx` the program's file, `KQVM-E1xx` the
load-time verifier, `KQVM-E2xx` the dynamic libraries and their compatibility, `KQVM-E3xx` the
fatal errors, `KQVM-E4xx` the refusals of `kqvm-confine`, which starts `kqvm` confined
([kqvm-confine.md](kqvm-confine.md) §3). A code never changes meaning.

### 6.1 The program's file

`kqvm: <file>: error[<code>]: <message>`; the program does not run.

| Code | Refusal | Message | Fix |
|---|---|---|---|
| `KQVM-E001` | unreadable | `cannot read the file` | name a file that exists and can be read |
| `KQVM-E002` | not an executable | `not a .kqx file` | run the `.kqx` the toolchain wrote |
| `KQVM-E003` | another format | `not a file of this format (version 2)` | rebuild with this toolchain |
| `KQVM-E004` | another byte order | `not little-endian` | rebuild with this toolchain |
| `KQVM-E005` | truncated | `truncated` | copy the file again, or rebuild it |
| `KQVM-E006` | a malformed type section | `malformed RTTI section` | rebuild the program |
| `KQVM-E007` | a malformed code section | `malformed TEXT section` | rebuild the program |
| `KQVM-E008` | a malformed header | `malformed header or metadata section` | rebuild the program |
| `KQVM-E009` | another ABI | `ABI mismatch: the file was built for <identity>, this VM is <identity>` | rebuild with the toolchain of this VM, or run the VM of the program's (`kqvm --abi`) |
| `KQVM-E010` | memory | `out of memory`; when the machine refuses to reserve the program's memory, followed by `: this machine cannot reserve a heap of <size>: give a smaller one (--heap-size or KOLOQ_VM_HEAP_SIZE; a command of the kit: KOLOQ_<COMMAND>_HEAP_SIZE)` | a smaller heap where the machine refuses the reservation (Linux under `vm.overcommit_memory = 2`, a `ulimit -v`); otherwise more memory for the machine |

### 6.2 The load-time verifier

Each rule refuses a module before any of its code runs (`vm/include/kqvm/verify.h` lists
them). Each violation is a line `kqvm verify: error[<code>]: <module>: function <n> (<name>),
word <w>: <rule> <detail>`, and the load fails with `error[KQVM-E100]: code refused by the
load-time verifier`. A module the toolchain wrote is never refused: a refusal is a damaged
or forged file, or one of another toolchain.

| Code | Rule | What it refuses |
|---|---|---|
| `KQVM-E100` | -- | the module: one of its functions breaks a rule below |
| `KQVM-E101` | V-O1 | an opcode unknown, or an instruction cut by the function's end |
| `KQVM-E102` | V-O2 | a function whose last instruction lets the program counter run past its end |
| `KQVM-E103` | V-S1 | a slot outside the frame |
| `KQVM-E104` | V-S2 | a call's or a count's window outside the frame |
| `KQVM-E105` | V-J1 | a jump outside the function or into an instruction |
| `KQVM-E106` | V-K1 | a constant index outside the function's constants |
| `KQVM-E107` | V-K2 | a type operand that names one of the VM's own types |
| `KQVM-E108` | V-I1 | a function, global, field, import or try index outside its table |
| `KQVM-E109` | V-T1 | a try entry not on the function's instructions |
| `KQVM-E110` | V-F1 | a local's slot outside the frame |
| `KQVM-E111` | V-N1 | a call to a native this VM does not have: update the runtime |
| `KQVM-E112` | V-G1 | a write to a `CONSTANT` global (a module's `val`) outside its module's `__init__` |

**Fix:** rebuild the module with this toolchain; for `KQVM-E111`, run it on the VM of its
toolchain.

### 6.3 A dynamic library

At the program's start: `kqvm: dl_open '<library>.kqd': error[<code>]: <message>`, and the
program does not run; through `lang.dynlib.load`, the `DynLibException`'s message is
`cannot load <file>: error[<code>]: <message>`, with the detail in parentheses when there is
one. The library's initialisation that fails is `kqvm: <file>: error[KQVM-E216]: the
initialisation of the library '<name>' failed`.

| Code | Refusal | Message | Fix |
|---|---|---|---|
| `KQVM-E201`, `KQVM-E202`, `KQVM-E203`, `KQVM-E218` | the compatibility section | §6.5 | §6.5 |
| `KQVM-E204` | not found | `library not found` | put it in the program's directory or a directory of `-l` |
| `KQVM-E205` | refused by the allowlist | `library not in the configured allowlist (KOLOQ_DYNLIB_ALLOWLIST)` | add it to `KOLOQ_DYNLIB_ALLOWLIST` |
| `KQVM-E206` | unreadable | `library file unreadable` | check the file's permissions |
| `KQVM-E207` | malformed | `malformed .kqd file` | rebuild the library |
| `KQVM-E208` | a relocation the linker never writes | `unsupported relocation` | rebuild the library with this toolchain |
| `KQVM-E209` | no room for its globals | `no room left for library globals (retry with a larger --dynlib-size)` | `--dynlib-size` |
| `KQVM-E210` | a symbol it needs is nowhere | `required symbol not found` | load the library that defines it first, or rebuild against the loaded one |
| `KQVM-E211` | a library it requires does not load | `required dependency not found` | make the dependency loadable (its own refusal names why) |
| `KQVM-E212` | no room for its types | `no room left in the program's type table for the library's types` | `--type-table` |
| `KQVM-E213` | memory | `out of memory` | more memory |
| `KQVM-E214` | another ABI | `built for another ABI identity` | rebuild it with the toolchain of this VM |
| `KQVM-E215` | refused by the verifier | `code refused by the load-time verifier` | as §6.2 |
| `KQVM-E217` | a type it shares with the program has another layout (a library without the compatibility section) | `<library>.kqd: the type <T> has another layout than the one already loaded …` | rebuild the library against the program's types |
| `KQVM-E216` | its initialisation fails | `the initialisation of the library '<name>' failed` | its `__init__` raised: see the exception |

### 6.4 Fatal errors

The program stops, with status 1: `kqvm: error[<code>]: <message>`.

| Code | Error | Message | Fix |
|---|---|---|---|
| `KQVM-E301` | the stack overflows | `stack overflow at opcode <op> in <function> at word <w> -- an endless recursion, or retry with a larger --stack-size` | end the recursion, or `--stack-size` |
| `KQVM-E302` | the heap is exhausted | `out of heap at opcode <op> in <function> at word <w> -- retry with a larger --heap-size` | `--heap-size`, or keep fewer objects alive |
| `KQVM-E303` | a native the VM does not have, at run time | `unknown native function <id> (in <function> at word <w>) -- this VM has no native with that id` | run the program on the VM of its toolchain |
| `KQVM-E304` | another instruction's fault (§3 rule 5) | `fault at opcode <op> in <function> at word <w> (<file>)` | a defect: report it with the program |
| `KQVM-E305` | an actor's fatal error | `fatal actor error (actor <n>): <what>` | as its message says; under `--host`, the actor stops alone (§1) |
| `KQVM-E306` | the runtime configuration | `<file>:<line>: <what>` ([runtime-config.md](runtime-config.md)) | fix the file |
| `KQVM-E307` | the actors' runtime does not start | `failed to start the actor scheduler`; when the system refuses a thread, followed by `: the system refused a thread (EAGAIN or ENOMEM, with <n> workers): give a smaller heap or fewer threads (--heap-size or KOLOQ_VM_HEAP_SIZE; --workers N)` (the timer manager and restart scheduler: the first part alone) | a smaller `--heap-size`, or fewer threads (`--workers N`): each thread reserves its stack and a malloc arena, which a limit on the address space (`ulimit -v`) can leave too little for |
| `KQVM-E308` | the stack cannot hold the first frame | `the stack is too small for a frame` | `--stack-size` |

The exceptions a program raises -- `ActorException`, `TypeCastException`,
`MailboxFullException`… -- are classes of the language, not codes of the VM: a program
catches them.

### 6.5 The compatibility section

The virtual machine reads the compatibility section
([`doc/format/compat.md`](../../format/compat.md)) from the format revision `f6`, and refuses
by the three codes below: the program's when it is loaded, a dynamic library's when it is, the check run
then, before any of the library's code runs (compat.md §4). At the program's start the refusal
is `kqvm: dl_open '<library>.kqd': <code and message>`, and the program does not run; through
`lang.dynlib.load`, the `DynLibException`'s message names the file, the status and the refusal in
parentheses (`cannot load shapes.kqd: compiled against another API (error[KQVM-E201]: …)`). The module that depends is
`the program`, or a library by its file's name (`plugin.kqd`); the library is named by its
module, its file's name without `.kqd`.

#### KQVM-E201 — a declaration no longer offered

A module -- the program, or a library already loaded -- was built against a declaration the
library being loaded no longer offers, or the library being loaded was built against one a
library already loaded no longer offers: removed, or renamed.

```text
kqvm: dl_open 'geo.kqd': error[KQVM-E201]: the program: compiled against another API of geo (geo.Point.x is gone)
```

**Fix.** Build the module again against this version of the library, or load the version it
was built against.

#### KQVM-E202 — a declaration offered changed

The library offers the declaration, with another fingerprint: its ABI changed (a field added
or retyped, a virtual method added, a parent added…). A member that changed is named before
its type.

```text
kqvm: dl_open 'geo.kqd': error[KQVM-E202]: the program: compiled against another API of geo (class geo_Point changed)
```

**Fix.** As KQVM-E201.

#### KQVM-E203 — a compatibility section malformed

The section cannot be read: cut, a string index out of its strings, its offers not sorted,
or of a version greater than the virtual machine reads (`COMPAT section of version 2, this VM
reads 1`).

**Fix.** Build the binary again with a toolchain of this virtual machine's version; a section
written by another producer follows `doc/format/compat.md`.

*(tested by the C tests `test_compat` and `test_kqd_compat` of `vm/tests/test_vm_loader.c`, on
sections and libraries written by hand; end to end by `vm/dynlib_compat` of `tests/vm/cases`, the
program linked against a library and the library loaded by `lang.dynlib.load`, and the
`apis` stage's dynamic loads)*

#### KQVM-E218 — a library linked in under another version or other offers

A dynamic library and the program, or a library already loaded, link in the same module
(the `linked` of their sections, compat.md §4 rule 3) under two package versions, or under
one version with other offers: the library being loaded is refused, before any of its code
runs, and the one loaded first goes on.

```text
error[KQVM-E218]: cart.kqd links `cart_api` 1.3.0, the program links `cart_api` 1.2.0: two versions (contents 103b9f7fb49da56d and b5bf26c169e5bb05): rebuild one against the other
```

**Fix:** rebuild one against the version the other links in.

## 7. Limited actors and programs

A **limited** actor is refused what touches the system or the whole process: a host runs an
untrusted package's actors so. A program can also be run limited entirely, with `kqvm --limit`. What follows
is what the VM refuses, and what that costs a program that runs limited.

### 7.1 The mask

Each actor has a **mask**, or none: an ordinary actor has none. A mask is given when the
actor is created, never changes, and is never taken away:
- the actors a limited actor creates have at least its mask;
- `kqvm --limit` puts one on the program's root, which every actor then inherits;
- a host gives one to the next actor it creates, with `lang.actor` (the natives
  `actor_mask_new`, `actor_mask_next_spawn`; `actor_mask_classes` tells the classes the
  calling actor's mask refuses, 0 for none).

A mask refuses **classes of natives**, and natives more or fewer by number:

| class | what its natives touch | its modules |
|---|---|---|
| `pure` (never refused) | nothing outside the process | text, collections, `math`, `crypto`, `hash`, `regex`, `compress`, `serialize`, `unicode`, `convert`, `lang.rtti`, `lang.reflect` but `set_global` |
| `service` | what a host always grants | the time (`sys` time, sleep, time zones), `random`, `crypto`'s random bytes, `log`, `metrics` and its health |
| `system` | the system | `io` (the console and files), `fs`, `os` (arguments, the environment), `sys` (the machine), `process`, `os.signal`, `net`, `net.tls`, `term` |
| `process` | the whole process | `os.exit`, `lang.dynlib`, `lang.ffi`, the collector's control (`lang.gc`), the VM's metrics (`lang.vm`), the administration of the actors (`lang.actor`'s registry, list, supervision, pools, an actor's image), `lang.actor.find`, `lang.reflect.set_global`, the host's log |

### 7.2 What a limited actor is refused

1. **A native its mask refuses** raises `CapabilityException`, naming its number and its
   module: `the native 0x0A01 (fs) is refused to this actor by its mask`. A runtime
   call of the administration the same way: `the runtime call 0x228 is refused …`.
2. **A global of a module that is not a constant**, when the mask refuses `process`:
   - writing it raises `CapabilityException`, naming it (`the global count cannot be written
     by this actor`);
   - **reading a `struct` or a tuple of the module declared `var` raises too** (`cannot be
     reached by its address`): its fields are read and written through the address of its
     bytes, and the VM refuses that address;
   - a `val` is read as always, and a `var` of a number, a string, a reference or an array
     too: only its write is refused;
   - the `__init__` of a module still gives its globals their values: a limited program
     starts as any other.
3. **The host hears of each refusal**: the VM calls the audit hook the host installed (the
   actor, what was refused); without a host, the refusal is the exception alone.

### 7.3 What it costs a limited program

- **A limited program cannot print** when its mask refuses `system`: the console is of that
  class. A program meant to run under `--limit system` writes through `log` (a `service`), or
  hands its output to a host.
- **It cannot exit early** under `process`: `os.exit` is refused; it ends when `main`
  returns, or by an exception.
- **A `var` struct or tuple of its module is out of its reach** under `process` (7.2, rule 2):
  declare it `val`, or keep it in a local variable or a field.
- **It cannot list, find, name or stop the actors of the process** under `process`: an actor
  reference it holds, or receives in a message, is its way to another actor.
- **An actor of a limited program cannot touch a mutable global at all**: the compiler refuses
  that to every actor (`KQC-E298`). The VM's refusal is for code the compiler did not write.
- **Nothing is slower**: an actor without a mask pays one test where a call leaves for a
  native, measured in the noise (the seven `cmp_*` programs, geometric mean −0.7 %).

*(tested by `vm/limited_actor`, `vm/limited_program`, `vm/limited_program_unknown_class`)*

## 8. The deterministic mode

`kqvm --deterministic [--seed N] <program.kqx>` runs a program so that a run can be replayed:
to reproduce a defect between actors, and to try a program under orders chosen from a seed
rather than by the machine. It is a tool for tests; the program and its file do not change,
and a run without the option pays nothing for it. It makes a run reproducible, not its code
deterministic in the sense of a compilation policy (language specification 16.4 r. 6): a
seed replays `time.now()` and `random`, and a policy's `nondeterministic-val-initializer`
still refuses them in a module `val`.

1. **One thread runs the program.** No worker, timer or restart thread is started: the thread
   that waits -- root for a reply, or for the end of the program -- runs the actors itself,
   one message (or one resumed wait) at a time. `--workers` above 1 is refused (status 1),
   and so is `--seed` without `--deterministic`; each pool reports no thread of its own.
   *(tested by `vm/deterministic_one_worker`, `vm/deterministic_seed_needs_the_mode`,
   `vm/deterministic_seed_malformed`)*
2. **The seed.** `--seed N` gives it; without it, one is drawn and printed on standard
   error before the program starts (`kqvm: deterministic seed 8123…`), so that a failing run
   is replayed by passing it. *(tested by `vm/deterministic_seed_printed`)*
3. **What is drawn from it**, each use from a stream of its own, so that one use does not
   shift another: which ready actor runs next; the program's `random` when the program does
   not seed it (`random.seed` still sets it); and what OpenSSL draws for the program's code --
   `crypto`'s random bytes and numbers, the keys it generates, the nonces of its signatures, a
   certificate's serial number -- the generators of the thread that runs the program replaced
   by two drawn from the seed. A call that waits for the outside (a TLS session on a socket)
   runs on a thread of its own, with OpenSSL's own generator (5).
   Reproducible, and so **no secret**: `kqvm` says it on standard error as the run starts
   (`kqvm: deterministic mode: cryptographic randomness is NOT secure (it comes from the
   seed)`); never run with the mode what needs one. A message runs to its end, or to its next
   wait, before another actor runs: the order explored is the order of messages, as actors
   see it. *(tested by `vm/deterministic_random_*` and `vm/deterministic_actors`)*
4. **The virtual clock.** `time.now`, `time.monotonic`, the timers, `within`, `schedule_at`
   and the supervision's windows read a clock that starts at 2026-01-01T00:00:00Z (in UTC,
   whatever the machine's zone) and moves only when every actor waits: to the next deadline,
   which then fires. `time.sleep` waits on it: an actor that sleeps lets the others run, and
   no real time passes. A program that waits for time to pass while it computes (a loop on
   `time.monotonic`) never sees it pass.
5. **The outside.** A call that waits for the outside -- a socket, a file, a process -- runs
   on a thread of its own, as without the mode; while one is in flight and nothing else can
   run, the virtual clock follows the machine's, never past the next deadline. What comes
   from outside, and when, is not reproducible: a run that talks to the network, reads the
   console, receives a system signal or depends on another process's timing may differ from
   one run to the next. A `sleep` is virtual for this process only: another process does not
   wait for it.
6. **What cannot run** stops the run: when every actor waits and nothing is due or awaited
   from outside, the program would wait forever; `kqvm` prints `kqvm: deterministic run (seed
   N): every actor waits and nothing is due` and exits with status 1.
7. **What one thread cannot do.** An actor whose message never ends (an endless loop) keeps
   the thread: nothing else runs, and `lang.actor.stop` cannot reach it.
8. **The faults** (`--faults`), drawn from the seed on each message the program sends, each
   with its probability: `drop`, the message is lost on its way -- its sender is not told, a
   `within` expires, an `await` without one ends the run as in 6; `full`, its mailbox is
   found full -- its class's `when_full` applies, as when its bound is reached; `reorder`, it
   overtakes some of the messages waiting before it; `delay`, it arrives later by the delay
   asked, on the virtual clock -- held meanwhile, the program's end waits for it, and it is
   posted then whatever its target's bound, or dropped, its caller's reply failed, if its target
   is gone; `kill`, on each message an actor starts, it fails at once, as if its handler had
   raised an `ActorException` ("killed by an injected fault") -- its `onError`, its caller's
   exception, its supervision. The same seed injects the same faults. *(tested by the
   `vm/deterministic_faults_*` cases)*
9. **The decisions** (`--schedule-log FILE`): one line each, the virtual time in nanoseconds
   first -- the seed; each actor run or resumed, among how many were ready; a timer or a
   restart that fired; the clock moved; each fault and its target. Two runs of one seed write
   the same file, byte for byte, unless the program talks to the outside (5): the proof that a
   run replays. The waits for the outside are not written.

## 9. The test bench's clock of the timers

A test can hold the clock of the actors' timers while the time of the system stays real. Two natives, which the bench of the standard library declares:

| id | native | what it does |
|---|---|---|
| `0x0406` | `timer_clock_manual()` | the actors' timers on the bench's clock from now on, stopped where the real one is: armed timers keep their remaining delay on it, and none fires by real time |
| `0x0407` | `timer_clock_advance(ms: int64)` | the bench's clock `ms` milliseconds on (0 or less: nothing); the timers then due fire at once, in the order of their deadlines, a periodic one once for the periods it missed, then again on its grid |

Only the user timers (`scheduleTimer`, `scheduleOnce`, `scheduleAt`, an image's) follow it: an
`await`'s deadline, a reply's, a restart's delay, `time.now`, `time.monotonic` and `time.sleep`
keep the real clock (or the deterministic mode's, section 8). Without the first native, the
timers read the real clock as before: the only cost is a test of a flag where a user timer is
armed or fired again, in the timers' thread, never in the interpreter's loop. *(tested by
`vm/timer_clock_manual`)*

## 10. The longest a message may run

The administration gives a class the longest a message of it may run, from its start
(system call `0x234`, asm guide 20.6), before the class's first spawn; its instances keep it.

- **A watchdog** -- a thread started with the first such class, none otherwise -- wakes every
  tenth of the shortest of these durations (between 1 and 100 ms) and marks each actor whose
  message has run past its longest, once per message. The time counts from the message's start,
  the waits of an `await` included.
- **The message is faulted where the VM already tests an interruption**: at a call and at a
  taken backward jump, in the interpreter, and every few thousand steps of a long native's loop
  -- `regex` (its match runs under a limit of steps that doubles, never past PCRE2's own, the
  deadline tested in between), `compress` (deflate takes its input by slices of 1 MiB,
  inflate is tested every 128 output chunks), `hash` and the digests of `crypto` (SHA-2,
  SHA-3, BLAKE3, SHA-1, HMAC, and a `Hasher`'s `update`: by slices of 1 MiB), and `serialize`
  (its encoder and decoder every 1 024 values, an image's capture and restore included: the
  deadline is the caller's, not that of the actor captured). A long native stopped there is not
  called again, as a pure native that failed is after a collection: it would no longer see the
  deadline. The fault replaces what the native would have raised: `serialize` raises no
  `SerializeException` for it. A native not listed is not interrupted: the fault takes effect
  at its return.
- **It is a fault, not an exception**: no handler catches it. A caller that waits receives
  `ActorException` (`the message ran past its longest (<n> ms), in <function> at word <w>`), and
  the actor's supervision meets it as any other fault -- a restart, from its image when the
  runtime gave one (`image_checkpoint`), or, unsupervised, the program's end (`KQVM-E305`) or,
  under `--host`, the actor's alone.
- **The cost**: none in the interpreter's loop, where the flag is already read; one test of an
  integer as a message begins and ends; without a class that has a duration, no thread.

*(tested by the KQA programs `39_message_deadline` and `40_regex_deadline`)*
## 11. The call context

A message carries a **call context** to the messages it sends: at most 8 string values, each key
and value of at most 256 bytes, and the cancellation of the call it belongs to.

- **The values.** A message's values are those its sender had when it sent it; a message
  sent while another runs carries that one's. `context_get(key)` reads one (`""` for none);
  `context_set(key, value)` sets one for the messages the current one sends from then on --
  the context is copied, never changed in place -- and is refused (`false`) for a ninth value,
  a key or a value longer than 256 bytes, or an empty key. The root's context starts empty.
- **The cancellation.** A call a future waits for (`await`, `async`) has a token of its own,
  a child of its sender's. `future_cancel(f)` cancels the call of `f` before its reply came
  (`false` otherwise): the `await` of `f` raises `CancelledException`; the call does not run if
  it still waits in its callee's mailbox; if it runs, it sees the cancellation at its next
  `await` (which raises `CancelledException`) and in `context_cancelled()`, and so do the calls
  it made, theirs, and so on. A message that runs is not interrupted: the cancellation is seen
  at an `await`. Without `CancelledException` in the program's libraries, `ActorException` is
  raised in its place, with the message `the call was cancelled`.
- **The deadline.** A message runs under the deadline it came with (`call_deadline_ns`): that of
  a call from another node (its delay), inherited by the calls it makes and theirs, none for a
  message sent without a reply. `context_remaining_ms()` gives the milliseconds left, rounded
  down: `0` once it has passed, `-1` without a deadline.
- **An image** writes a waiting message's context, and the actor made from it runs the message
  with it (image.md section 7).
- **The cost**: one allocation for a call a future waits for (its token), a reference counted
  for the others, a test of a pointer as a message begins. Measured on 200 000 `await` of one
  worker: 0.70 s of CPU against 0.71 s without (the median of nine alternated runs).

The natives are `actor_context_get` (`0x050D`), `actor_context_set` (`0x050E`),
`actor_context_cancelled` (`0x050F`), `actor_context_remaining_ms` (`0x0534`) and
`actor_future_cancel` (`0x052D`); the standard library declares them. *(tested by `vm/actor_call_context` and `serialize/image_context`)*

**The call id and the trace** (frames.md, guide 88.9). Every message a handling or the program sends is a
call with an id of 128 bits, written as 32 lowercase hexadecimal digits: a call to another node
draws it when it is written, from the system's secure generator, and keeps it when a `NOT-HERE`
sends it again; a call within the process draws it when its handling first reads it. A call's id
is never inherited. A trace (W3C Trace Context, version 00) is never begun by the runtime: the
program takes one (`trace_begin`), or a call from another node brings it; every call sent while it
is current carries it, under a parent id of its own. A timer, a signal and a lifecycle message
carry none, and a signal and a lifecycle message have no call id. An `await ... within` gives the
callee of the process the deadline of its limit, when it ends before the one the caller runs
under; a plain `await` passes on the caller's only, a call without a reply none. That deadline
does not drop the message: begun after it, it runs with no time left (`expire_ns`, the deadline past
which a message is dropped, stays the one of a link or of the chain of callers). The natives are
`actor_message_id` (`0x0535`), `actor_trace_id` (`0x0536`) and `actor_trace_begin` (`0x0538`).
*(tested by `lang.actor/message_id`, `net.link/participants` and `test_vm_remote`)*


## 12. The node's arrival policy

The runtime of a node keeps two tables that every message offered to an actor meets before its
mailbox; the VM applies them itself -- no code of the program runs on the sender's thread.

- **Held actors** (`arrival_hold(actor)`, `arrival_release(actor)`): the messages to a held
  actor wait out of its mailbox, in order, without a time limit and outside its bound; a caller
  waits for its reply as usual. `arrival_release` makes them enter the mailbox in order -- counted
  in its bound then, never refused for it: they were admitted when they were held -- schedules
  the actor, and returns their count. An actor made to sleep and woken again by the runtime is
  the case it is for.
- **Refusals** (`arrival_refuse(sender, target, until_ms)`, `arrival_allow(sender, target)`):
  the messages of `sender` to `target` (the nil actor: any, on either side) are refused, for good
  (`until_ms` 0) or until that instant (milliseconds since the epoch, on the program's clock);
  a later refusal of the same pair replaces it, and an expired one is removed as it is met. A
  refused call a caller waits for raises `ArrivalRefusedException` (`refused on arrival`;
  `ActorException` where the libraries have none yet); a call nobody waits for is dropped and
  counted in the target's `dropped()`.
- **The cost**: without a refusal, one relaxed read of a counter per message offered; a held
  actor is a flag read under the mailbox's lock the offer takes anyway. Measured on a million
  messages of one worker: 0.21 s of CPU against 0.22 s (medians of nine alternated runs).

The natives are `arrival_hold` (`0x052E`), `arrival_release` (`0x052F`), `arrival_refuse`
(`0x0530`) and `arrival_allow` (`0x0531`), of the `process` class of the mask (section 7).
*(tested by `vm/actor_arrival_policy`)*


## 13. Streams

An actor method that returns `stream<T>` gives its values one by one to the reader of its call:
`yield v` in the method (`stream_yield`, `SYIELD`), `for await v in s` in the reader
(`stream_next`, `SNEXT`; `stream_next_within`, `SNEXTW`, with a time limit).

- **Opening.** The call is an `async` call (`actor_call_async`): the stream's handle is its
  future, the correlation of the call. A stream is cold: when the method's result is a
  `stream<T>` (a `STREAM` descriptor), the call is held -- its arguments taken as at any call --
  and sent at the stream's first `SNEXT`, where what refuses it comes out (`MailboxFullException`,
  `ActorStoppedException`); a stream cancelled before any read never sends it, and nothing runs.
  A method of another result type runs at once, its values waiting for the reader. A call
  nobody reads (one without a reply) gives its values to nobody.
- **Reading.** `SNEXT A, B`: R[A] is `true` when a value came and R[A+1] the value (a struct or
  a tuple in the slots after it); at the end R[A] is `false`. The values come in the order they
  were given. A method that ends ends the stream once its values are taken; a method that fails
  raises its exception at the reader's `SNEXT` after the values it gave before. Reading a stream
  past its end, or a handle that is no stream, stops the program, as a future awaited twice.
- **The time limit.** `SNEXTW A, B, C` waits at most R[C] ms, then raises `ActorTimeoutException`;
  the wait stays valid: the next value goes to the next `SNEXT`.
- **Credits.** At most `credits` values wait for the reader (16; `[stream] credits` in the
  producer's descriptor, runtime-config.md). Past them the producer waits for room at its
  `yield` (`when_full = "wait"`), or the oldest value is dropped (`"drop-oldest"`). Without a
  scheduler (the root drains the actors itself), the producer never waits.
- **Cancellation.** `actor_future_cancel(s)` ends the reader's part (the compiler calls it when
  a `for await` is left early, by `break`, `return` or an exception): the values that wait are
  dropped, a producer waiting for room is woken, and its next `yield` raises `CancelledException`
  (`ActorException` where the libraries have none yet), which ends its method unless it catches
  it.
- **In KQA** (`doc/asm/guide`, appendix A): `stream_next f, s`, `stream_next_within f, s, ms`, `stream_yield v`.
- **Each wait**, of the reader for a value as of the producer for room, is a correlation of its
  own: it waits as an `await` does -- in place at the root, giving its worker back in an actor.
  A reader that is an actor runs its `onBeforeAwait()` before each `SNEXT` (spec 11.6).
- **The handle's type** is `STREAM` (rtti.md, kind 17), read as a `FUTURE`: a stream crosses no
  actor.

*(tested by `test_vm_streams` (the C tests) and `41_streams` (tests/vm/kqa))*

## 14. References to actors of other processes (proxies)

A reference to an actor of another process is a **proxy**: what the program
holds has the form of any actor reference, an id, with **bit 63 set** -- no local actor has
such an id. The VM keeps its proxies in a table of their own:

- **Looked up only for an id no local actor has**: a call between actors of one process finds
  its target as before and pays nothing for the proxies.
- **One proxy per identity and epoch**: the actor's absolute URL, the epoch of the
  identity it designates, the contract it is held by (its class's or actor
  interface's canonical name), the link to the actor's node.
- **With no link to its node yet**, nothing leaves:
  - a call that waits for its reply (`await`, `async`) raises `ActorUnreachableException`,
    whose `target` is the actor's URL (`ActorException` where the libraries have no such class);
  - a call without a reply is dropped and counted, as one that finds a full mailbox.
- **A link lost** fails at once every call waiting for its reply through it,
  `ActorUnreachableException`: whether it was handled is not known, and it is not sent again
  (at most once). The proxy stays valid: its next call goes by the link open then to the same
  node -- the latest of that peer's links that is open --, which it keeps; with none, it is refused as
  above.
- **A wait through a proxy is never without a limit**: what neither `within`, nor
  `call_wait_timeout`, nor the deadline its handling inherited from its chain of callers bounds
  ends at `--remote-timeout` (30 s), `ActorTimeoutException` (`call timed out after 30000 ms
  (the remote default)`), and the delay its message carries is that limit -- the deadline the
  actor called handles it under, whose waits it ends with `inherited()` true. A handling under a
  deadline inherited takes no default, longer than the default or shorter. `all_responses` and
  `first_response` without a time limit take none either.
- **A proxy forgotten** makes a call through it raise `StaleReferenceException`.

The link between two nodes is `net.link` (guide 141); the frames it carries,
`doc/format/frames.md`.

*(tested by `test_vm_proxies` (the C tests) and `modules/net.link/reconnect`)*
