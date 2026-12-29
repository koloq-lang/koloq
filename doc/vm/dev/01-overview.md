# 1. Overview

> **In short.** `kqvm` is the Koloq virtual machine written in C99. It loads a `.kqx`
> executable produced by the toolchain (`kqc`, `kqa`, `kql`) and executes its **32-bit
> instruction words** as they are loaded, on a **frame-register** machine: each function
> runs in a window of 16-byte slots, and its operands are slot numbers. It provides the
> heap and its garbage collector, exceptions, actors and their scheduler, the native
> calls of the standard library and the loading of `.kqd` libraries. A single set of
> sources produces the production VM `kqvm`, the debugger `kqvm-dbg` and the test variants.
>
> **The value model, in one sentence**: a frame slot holds a scalar, a reference or an
> address, under the tag of its type; a struct or a tuple by value occupies a tag slot
> followed by `⌈width / 16⌉` payload slots, and is copied slot by slot
> ([2.3](02-memory.md#23-the-frame-slot-kqvm_slot_t), [3.6](03-types-and-rtti.md#36-by-value-composite-by-reference-composite)).

| | |
|---|---|
| **Code** | `koloq/vm/`; entry point `src/main.c`; build `Makefile` (POSIX) and `CMakeLists.txt` (POSIX and Windows) |
| **Prerequisites** | none |

---

## 1.1 Source code layout

```
vm/
├── include/kqvm/        headers, one per subsystem
├── src/
│   ├── main.c          command line, runtime startup and shutdown
│   ├── core/           VM core: loader, interpreter, shared runtime, memory, RTTI, .kqd
│   ├── gc/             garbage collector: accounting, marking/sweeping, compaction
│   ├── actor/          actor registry, schedulers, timers, supervision
│   ├── native/         standard library natives, one file per module
│   ├── debug/          DAP server of kqvm-dbg
│   ├── pal/            platform abstraction layer (POSIX, Windows)
│   └── launcher/       Windows launcher of the tools hosted by the VM (outside the VM)
├── tests/              C unit tests (one binary per test_*.c file)
├── bench/              measurements and conformance sweeps
├── tools/              table generators and checks
├── vcpkg-overlays/     vcpkg ports of the Windows build
└── third_party/blake3/ embedded BLAKE3 (crypto module)
```

### The layered architecture

The interpreter is the centre: loading gives it the program's tables, the memory layer
gives it slots and types, the other modules provide it a service. Only the PAL talks to
the operating system. The arrows give the main direction of the calls.

```mermaid
flowchart TB
    MAIN["src/main.c<br/>options, startup, shutdown, exit code"]
    subgraph LOAD ["Loading"]
        PG["core/program.c<br/>.kqx: TEXT as words, functions,<br/>fields, imports"]
        LD["core/loader.c<br/>header, types, globals, arena"]
        MD["core/metadata.c<br/>interfaces"]
        DI["core/debuginfo.c<br/>files and lines"]
    end
    subgraph EXEC ["Execution"]
        VM["core/cpu.c<br/>kqvm_vm_run: interpreter,<br/>calls, exceptions, native adapter"]
        RTM["core/runtime.c<br/>shared runtime: allocation, conversions,<br/>syscalls, actor waits"]
        NAT["native/*_natives.c<br/>standard library"]
        GLU["core/actor_glue.c<br/>messages as frames"]
        ACT["actor/actor.c<br/>actors, schedulers,<br/>timers, supervision"]
        DYN["core/dynlib.c, dynlib_load.c<br/>.kqd libraries"]
        DBG["core/debug.c, debug/dap_*.c<br/>hooks and DAP server"]
    end
    subgraph DATA ["Memory and types"]
        MEM["core/memory.c, value.c<br/>arena, allocator, value codec"]
        RT["core/rtti.c<br/>types, globals"]
        GC["gc/gc.c, trace.c, compact.c<br/>collection and compaction"]
        DCP["core/deepcopy.c<br/>copy between heaps"]
    end
    PAL["pal/pal_posix.c or pal_win32.c<br/>memory, threads, locks, files, time"]

    MAIN --> PG
    PG --> LD
    PG --> MD
    PG --> DI
    MAIN --> VM
    MAIN --> ACT
    VM --> RTM
    VM --> NAT
    VM --> GLU
    GLU --> ACT
    RTM --> ACT
    VM -.-> DBG
    DYN --> PG
    ACT --> DCP
    VM --> MEM
    VM --> RT
    NAT --> MEM
    MEM --> GC
    GC --> RT
    EXEC --> PAL
    DATA --> PAL
    LOAD --> PAL
```

### `src/`

| Directory | Files | Role |
|---|---|---|
| `src/` | `main.c` | options, runtime startup and shutdown (1.3, 1.5) |
| `src/core` | `cpu.c` | the interpreter (`kqvm_vm_run`, all the instructions), calls and the call stack, exceptions, the native adapter, the frame walk for the collector ([05](05-execution.md), [06](06-calls.md)) |
| | `program.c` | reading a `.kqx`: TEXT as words, function table, field table, imports block; loading a `.kqd` ([04](04-loading.md)) |
| | `loader.c` | what the loaders share (`loader_internal.h`): byte reader, header, string pool, type registry, globals, arena, ABI identity |
| | `runtime.c` | the runtime shared by the interpreter and the natives: `kqvm_cpu_t` state, allocation (`kqvm_cpu_heap_alloc`), arrays, conversions (`kqvm_cpu_cast_value`), syscalls, native calling convention, actor waits and replies |
| | `io_reactor.c` | the I/O reactor: one thread and one PAL poller for the socket calls of actors that would wait (`kqvm_cpu_io_start`, [13.6](13-natives.md#socket-calls-the-io-reactor)) |
| | `actor_glue.c` | an actor message laid out as a frame, creation and sending from the actor instructions ([15](15-actors.md)) |
| | `memory.c`, `value.c` | arena, allocator, value codec ([02](02-memory.md), [10](10-allocator.md)) |
| | `rtti.c` | type and global tables ([03](03-types-and-rtti.md)) |
| | `deepcopy.c` | deep copy of an object graph (`clone`, actor boundary) |
| | `dynlib.c`, `dynlib_load.c` | search path, registry and loader of `.kqd` files ([17](17-libraries.md)) |
| | `metadata.c` | interfaces section, compared with that of each loaded `.kqd` |
| | `debuginfo.c` | DEBUG section (files and lines of stack traces) |
| | `debug.c` | debugger hooks |
| `src/gc` | `gc.c`, `trace.c`, `compact.c` | generation accounting, marking and sweeping, compaction ([11](11-garbage-collector.md), [12](12-compaction.md)) |
| `src/actor` | `actor.c` | registry, mailboxes, schedulers, timers, supervision ([15](15-actors.md), [16](16-supervision.md)) |
| `src/native` | `<module>_natives.c` | natives called by `calln` ([13](13-natives.md), [14](14-native-catalogue.md)); `unicode_data/` and `unicode_names.c` hold the generated Unicode tables |
| `src/debug` | `dap_server.c`, `dap_json.c` | DAP protocol ([18](18-debugger.md)) |
| `src/pal` | `pal_posix.c`, `pal_win32.c` | one implementation of `pal.h` per platform: memory, time, threads, locks, files, console, sockets and the poller (`pal_poller_*`: epoll, kqueue) |
| `src/launcher` | `koloq_launcher_win32.c` | standalone Windows executable, with no VM code, built by CMake only |

### `include/kqvm/`

`kqvm.h` is the umbrella header: it includes the headers of the shared subsystems
(configuration, PAL, types, opcodes, RTTI, `cpu.h`, memory, loader, `.kqd`, GC, actors,
natives).

| Header | Contents |
|---|---|
| `kqvm_config.h` | compile-time switches: `KQVM_ENABLE_<MODULE>`, `KQVM_ENABLE_DEBUG`, default size of the `.kqd` region |
| `types.h` | `kqvm_val_t`, primitive type identifiers, sizes, value codec |
| `opcode.h` | `enum kqvm_op` (the value of each opcode), the forms, and under `KQVM_OPCODE_TABLE` the `kqvm_op_sig` table (form, mnemonic, operands); generated by `tools/gen_opcodes.py --c-header` |
| `vm.h` | the machine: `kqvm_slot_t`, `kqvm_fn_t`, `kqvm_local_t`, `kqvm_try_t`, `kqvm_field_t`, `kqvm_prog_t` (a module), `kqvm_ci_t`, `kqvm_vm_t`, the word macros (`KQVM_OP`, `KQVM_A`…), function references (`KQVM_FNREF`) |
| `program.h` | `kqvm_program_t`, `kqvm_load_kqx_file`, `kqvm_program_bind_imports`, `kqvm_abi_identity` |
| `loader.h`, `loader_internal.h` | `kqvm_load_status_t`; what the loaders share (reader, header, RTTI tables, arena) |
| `cpu.h` | `kqvm_cpu_t`, the state shared by the interpreter, the runtime and the natives, and the natives' helper functions |
| `memory.h`, `gc.h`, `compact.h` | `kqvm_mem_t`, allocator, collection, compaction |
| `rtti.h` | type and global descriptors, precomputed facts |
| `io.h` | the I/O reactor's interface: `kqvm_io_ops_t`, `kqvm_cpu_io_start`, `kqvm_io_closing` |
| `actor.h`, `actor_glue.h` | actors, scheduler, timers, restarts; the interface between the actor engine and the interpreter |
| `native.h`, `map_layout.h`, `tz_data.h`, `unicode_names.h` | native dispatch and structures specific to some modules |
| `dynlib.h` | `.kqd` registry, code addresses of traces |
| `metadata.h`, `version.h` | interfaces section; toolchain version (`KQVM_VERSION`) |
| `debuginfo.h`, `debug.h`, `dap.h`, `dap_json.h` | DEBUG section, debugger hooks, DAP server |
| `pal.h` | platform interface |

> **Why the interpreter fits in one function.** All the instructions share the local
> variables of `kqvm_vm_run` (`base`, `fn`, `mod`, `pc`, the current word `w`): the C
> compiler keeps them in machine registers. Writing them in a single function, around a
> single dispatch table, is a deliberate choice ([05](05-execution.md)). What does not
> need these variables (conversions, syscalls, actor waits) lives in `runtime.c`.

## 1.2 From source to execution

The VM sees only the `.kqx`. Everything before it belongs to the toolchain.

```mermaid
flowchart LR
    subgraph TC ["Toolchain"]
        direction LR
        KQ["program.kq"] -->|kqc| KQA["KQA<br/>textual assembler"]
        KQA -->|kqa| KQO[".kqo objects"]
        KQO -->|"kql, with the .kqs libraries"| KQX["program.kqx"]
    end
    subgraph VM ["kqvm"]
        direction TB
        L["kqvm_load_kqx_file<br/>header, TEXT, RTTI, DEBUG, arena"] --> I["kqvm_vm_init<br/>entry window on the stack region"]
        I --> B["kqvm_bind_libraries<br/>dependent .kqd, imports bound"]
        B --> R["kqvm_vm_run<br/>root VM"]
        R -.->|"aspawn"| W["scheduler<br/>one VM per actor, on worker threads"]
        R -.->|"lang.dynlib"| KQD[".kqd libraries"]
    end
    KQX --> L
```

KQA can also be written by hand and assembled without going through `kqc`, which many
tests do.

Each section described by the `.kqx` header has a precise destination in the VM:

| `.kqx` section | Becomes |
|---|---|
| DATA, POOL | copied at the start of the **arena** ([02](02-memory.md)) |
| BSS | a zeroed range of the arena, after POOL (the file gives only its size) |
| TEXT | an array of 32-bit words outside the arena (`kqvm_program_t.text`), read little-endian in host order; each function points to its words (`kqvm_fn_t.code`). The root VM and the actors' VMs share them read-only ([04](04-loading.md)) |
| RTTI | the `kqvm_rtti_table_t` table (types, globals, [03](03-types-and-rtti.md)), then the function table (`kqvm_fn_t`: slots, locals, `K[]`, `try`), the field table (`kqvm_field_t`) and the imports block, stored in the program's module (`kqvm_prog_t`) |
| DEBUG (optional) | the file and line tables of stack traces and of the debugger (`kqvm_debug_parse`) |
| metadata | the interfaces the program was compiled against, compared with those of each loaded `.kqd` |

## 1.3 Starting a program

`main` runs, in this order (`kqvm_main`, then `kqvm_run`):

```mermaid
sequenceDiagram
    participant M as main
    participant L as loader
    participant R as runtime
    participant V as root VM
    M->>M: pal_console_init, pal_runtime_init
    M->>M: VM options, .kqd directories, program arguments
    M->>R: kqvm_modules_init
    M->>L: kqvm_load_kqx_file(heap_size, stack_size)
    L-->>M: kqvm_program_t (arena, RTTI, functions, fields, imports)
    M->>R: kqvm_globals_t view on the root's DATA, POOL, BSS
    M->>R: actor registry, signal handler, runtime.toml
    M->>R: scheduler (N threads), default pool "actors"
    M->>R: timers, then deferred restarts
    M->>V: kqvm_cpu_init, kqvm_vm_init
    M->>V: kqvm_bind_libraries: dependent .kqd and their __init__, imports bound
    M->>V: kqvm_vm_run(vm, 0)
    V-->>M: HALTED or FAULTED
    M->>R: if HALTED: drain the scheduler, broadcast onStop, drain again
    M->>R: stop timers and restarts, then the scheduler
    M->>R: destroy signals, registry, program, modules
    M->>M: exit code
```

- **Process state first.** `pal_console_init` puts the standard streams in binary mode
  (Windows; nothing to do on POSIX). `pal_runtime_init` puts the process in the state the
  VM expects:
  - **POSIX: `SIGPIPE` ignored**, as CPython does at startup. A write to a closed socket
    or pipe then fails with `EPIPE`, which the natives raise as an exception; the default
    action would kill the VM, its output still in the buffer. A program that installs its
    own handler (module `signal`) keeps it.
  - **POSIX: `SIGXFSZ` ignored**: a write past the file size limit fails with `EFBIG`, raised
    as an exception like a full disk. At the end of a run, `pal_console_close` turns a
    refused write of the standard output (`ENOSPC`, `EDQUOT`, `EFBIG`) into a message and
    the status 1.
  - **Linux: transparent huge pages refused** for the process
    (`prctl(PR_SET_THP_DISABLE)`). glibc's malloc would serve each thread's arena in
    2 MB pages, with no measured speed gain.
  - Both are **undone in a child process** before its `exec` (`pal_process_spawn`): they
    survive `exec`, and the launched program did not ask for them. CPython does the same
    for `SIGPIPE` and `SIGXFSZ`.
- **The root's globals are a view, not a copy.** `root_globals` designates the first
  `heap_base` bytes of the root's arena. Each created actor receives this same view: its
  reads and writes of globals land in the root's buffer, under the same lock
  ([2.7](02-memory.md#27-globals-shared-between-actors)).
- **Native modules are initialised before the first worker thread.** `kqvm_modules_init`
  calls the `_init` of each compiled module (`KQVM_ENABLE_<MODULE>`);
  `kqvm_modules_destroy` does the reverse, in reverse order.
- **An unusable `runtime.toml` stops the VM** before any execution, with the file name
  and the line (`kqvm_runtime_config_load`).
- **Libraries are bound before `main`.** `kqvm_bind_libraries` opens each dependency of
  the imports block through the registry (`kqvm_cpu_dynlib_open`: its `__init__` then
  runs, as a nested call on the root VM), then binds the import table
  (`kqvm_program_bind_imports`). A symbol no library exports stops the VM
  ([4.8](04-loading.md#48-imports-and-binding), [17](17-libraries.md)).
- **Shutdown order matters.** Timers and deferred restarts are stopped and joined
  **before** the scheduler, because their threads dereference it.
- **Normal end.** When the root stops (`halt`, or return from the entry function),
  `main` waits for the running work to finish (`kqvm_scheduler_drain`), stops timers and
  restarts, sends `onStop` to each actor still alive
  (`kqvm_actor_registry_broadcast_stop`), then waits again. On a fault of the root, none
  of this happens: the threads are only stopped.
- **`os.exit` from the root** (`cpu.exit_requested`) ends the process at once, outputs
  flushed (`pal_process_exit_now`), without waiting for the actors; except under the
  debugger, whose client waits for the end events.

Under `kqvm-dbg --dap-server`, the program path and its arguments come from the client's
`launch` request, and `main` waits for `configurationDone` before `kqvm_vm_run`
([18](18-debugger.md)).

## 1.4 The binaries

All the variants are compiled from **the same sources**: `src/main.c`, `PAL_SRC` and
`CORE_SRC` of the `Makefile`. Only the compiler options change.

```mermaid
flowchart LR
    SRC["src/main.c + PAL_SRC + CORE_SRC<br/>+ bin/libblake3.a"]
    SRC -->|"-O2 -flto"| KQVM["bin/kqvm"]
    SRC -->|"KQVM_ENABLE_DEBUG=1"| DBG["bin/kqvm-dbg"]
    SRC -->|"KQVM_GC_STRESS, KQVM_GC_COMPACT_STRESS"| ST["bin/kqvm_gcstress<br/>bin/kqvm_compactstress"]
    SRC -->|"-O1 -g -fsanitize=address,undefined"| AS["bin/kqvm_asan<br/>bin/kqvm_asan_gcstress<br/>bin/kqvm_asan_compactstress"]
    SRC -->|"-O1 -g -fsanitize=thread"| TS["bin/kqvm_tsan"]
    T["tests/test_x.c + PAL_SRC + CORE_SRC"] --> TB["bin/test_x"]
```

| `make` target | Definitions | Use |
|---|---|---|
| `bin/kqvm` | none (`-O2 -flto`) | the production VM |
| `bin/kqvm-dbg` | `KQVM_ENABLE_DEBUG=1` | debugger, DAP server with `--dap-server` ([18](18-debugger.md)) |
| `bin/kqvm_gcstress` | `KQVM_GC_STRESS=64` | a young collection every 64 allocations |
| `bin/kqvm_compactstress` | `KQVM_GC_COMPACT_STRESS=128` | a compaction every 128 allocations, between two instructions ([5.7](05-execution.md#57-safe-points)) |
| `bin/kqvm_asan` | ASan + UBSan, `-O1 -g` | invalid memory accesses named |
| `bin/kqvm_asan_gcstress` | ASan + `KQVM_GC_STRESS=64` | both at once |
| `bin/kqvm_asan_compactstress` | ASan + `KQVM_GC_STRESS=64` + `KQVM_GC_COMPACT_STRESS=128` + `KQVM_HEAP_VALIDATE` | the slowest, on demand |
| `bin/kqvm_tsan` | ThreadSanitizer, `-O1 -g` | races between the threads of actors, supervision and the registry; incompatible with ASan |
| `tsan2` | ThreadSanitizer | builds the actor tests under `bin/tsan2/` and runs them |
| `bin/test_<name>` | none | a unit test, from `tests/test_<name>.c`; a few tests also have a stress, compactstress or ASan variant (`bin/test_vm_gc_stress`, `bin/test_vm_objects_asan`…) |

`make` (target `all`) builds `bin/kqvm` and `bin/kqvm-dbg`. `make test` builds and runs
the unit tests. The other targets are built on demand. `make print-CORE_SRC` prints the
expanded value of a variable, for a tool that must compile exactly the same list of
files. Chapter [19](19-tests.md) says when to use each binary.

**The CMake build** produces the same VMs from static libraries: `kqvm_pal` (the
platform's PAL), `kqvm_core` (for `kqvm`) and `kqvm_core_dbg` (for `kqvm-dbg`), both built
from `KQVM_CORE_SOURCES`. The targets `kqvm_gcstress`, `kqvm_compactstress` and, with MSVC,
`kqvm_asan` are excluded from the default target. On Windows, CMake also builds
`koloq-launcher`. **The interpreter dispatches only by computed goto** (the "labels as
values" extension of GCC and Clang, [05](05-execution.md)): MSVC lacks it and does not
compile `cpu.c`.

**External dependencies**: zlib, PCRE2 (`regex`), OpenSSL 3 (`crypto`, TLS), libffi
(`ffi`). `make check-deps` (`tools/check_deps.sh`) diagnoses them before compiling, by
compiling and linking a small program per library. A module whose library is missing is
removed by emptying its `KQVM_*_CFLAGS` and `KQVM_*_LDFLAGS` variables and passing
`-DKQVM_ENABLE_<MODULE>=0`. To add a definition without rewriting `CFLAGS`, use
`KQVM_EXTRA_CFLAGS`: a `CFLAGS=...` on the command line erases the include paths of the
third-party libraries.

**Zero warnings**: everything compiles with `-std=c99 -Wall -Wextra -Wpedantic`.
Third-party headers are included with `-isystem`, and BLAKE3 is compiled separately into
`bin/libblake3.a` with its own options, so that these warnings concern only the VM's
code. The warnings specific to computed goto are silenced by a `#pragma` around
`kqvm_vm_run` only.

> **The debugger costs `kqvm` nothing.** The hooks of `debug.h` (`KQVM_DEBUG_HOOK`,
> `KQVM_MEM_ACCESS_HOOK`, `KQVM_DEBUG_EXCEPTION_HOOK`, `KQVM_DEBUG_ACTOR_SPAWN_HOOK`)
> expand to `((void)0)` when `KQVM_ENABLE_DEBUG=0`. `tools/check_release_seams.sh` proves
> it: it compiles `kqvm` with and without the hook calls and requires two binaries
> identical byte for byte.

## 1.5 Running a program

```
kqvm [vm-options] <program.kqx> [program-arguments...]
```

The VM's options are read up to the first word that is not one: that is the program,
and **everything after it** belongs to the program, including words starting with `-`.
A `--` before the program ends the options (useful for a path that starts with a dash);
a `--` right after the program is removed.

```
kqvm --heap-size 64M  app.kqx  --verbose  input.txt
     └── VM option ─┘ └ prog ┘ └─ os.args(): ["--verbose", "input.txt"] ─┘
```

| Option | Effect | Default |
|---|---|---|
| `--heap-size SIZE` | heap size of each actor; never below what the `.kqx` declares ([4.2](04-loading.md#42-bounded-reading-and-the-header)) | `KOLOQ_VM_HEAP_SIZE`, else 1 MiB |
| `--stack-size SIZE` | size of the stack region of each actor, where frame slots live; never below what the `.kqx` declares | `KOLOQ_VM_STACK_SIZE`, else 1 MiB |
| `--workers N` | threads of the actor scheduler (at least 1) | `[runtime.pools.actors].threads` of `runtime.toml`, else the number of cores |
| `-l DIR`, `--lib-dir DIR` | adds a `.kqd` search directory (repeatable, 256 at most) | `KOLOQ_LIB_DIR`, else `./lib` |
| `--dynlib-size SIZE` | region reserved for the globals of `.kqd` libraries (`0` accepted) | 1 MiB |
| `--dynlib-allow NAMES` | list of allowed `.kqd`, separated by commas | no restriction |
| `--frozen-size SIZE` | size of the frozen region ([2.11](02-memory.md#211-the-frozen-region)); `0`: none | 64 MiB |
| `--frozen-remote-share P` | share of the frozen region, in percent, kept for values frozen for other nodes' messages | 25 |
| `--limit CLASSES` | a limited program: refuses the natives of the named classes (`system`, `process`, `service`) | no limit |
| `--type-table N\|max` | number of entries of the program's type table ([3.14](03-types-and-rtti.md#314-fixed-limits)) | `max` |
| `--deterministic` | one worker per pool; what the run draws comes from a seed | |
| `--seed N` | the seed of the deterministic mode | drawn and printed |
| `--faults SPEC` | faults the deterministic mode injects (`drop`, `full`, `reorder`, `delay`, `kill`) | none |
| `--schedule-log FILE` | the deterministic mode's decisions, one per line | |
| `--host` | run in a host: an actor nobody supervises stops alone, the program goes on | |
| `--node NAME` | with `--host`: the node's identity for `net.link` | |
| `--layouts` | prints the layouts of the program's classes, structs and enums, without running it | |
| `--abi` | prints the ABI identity a binary must carry to run on this VM | |
| `--accepts-abi IDENTITY` | returns 0 when a binary of that identity runs on this VM, 1 otherwise | |
| `--version` | prints `kqvm <version>` and returns 0 | |
| `-h`, `--help` | prints the usage and each option, returns 0 | |
| `--dap-server` | `kqvm-dbg` only: waits for a DAP client on stdin/stdout | |
| `--dap-listen ADDRESS` | `kqvm-dbg` only: waits for a DAP client on a Unix socket or `127.0.0.1:<port>` | |
| `--isolated` | `kqvm-dbg` only: the program and its actors get the isolated native mask | |

`SIZE` is a number of bytes or a number followed by `k`, `m` or `g` (`512k`, `64M`),
optionally by `b`. An unknown option (`kqvm: unknown option …`), a missing value or an
invalid value is an error (exit 1); so are more than 256 `-l` (exit 2). Without a
program, `kqvm` prints the usage on stderr and returns 2.

A created actor inherits the heap and stack size of its creator.

**Environment variables read by the VM**: `KOLOQ_LIB_DIR`,
`KOLOQ_DYNLIB_ALLOWLIST` (takes precedence over `--dynlib-allow`), `KOLOQ_FFI_ALLOWLIST`,
`KOLOQ_VM_HEAP_SIZE` and `KOLOQ_VM_STACK_SIZE` (below `--heap-size`/`--stack-size`, same
syntax: `512k`, `64M`, `1G`, `64MB`; a malformed value stops the VM:
`kqvm: invalid KOLOQ_VM_HEAP_SIZE value: …`), `KOLOQ_RUNTIME_DIR`,
`KOLOQ_RUNTIME_CONFIG` (read at startup, [15.17](15-actors.md#1517-the-default-wiring-srcmainc)),
`KOLOQ_STD_LIB` (directory of `unicode_names.dat`, and of
`resources/datetime/tzdata.dat`).

**Debug traces**, read once, on stderr: `KQVM_TRACE_LOAD` (typed reads and writes,
`getf`, `callr`, composite `ret`), `KQVM_TRACE_CAST` (`cast`, `istype`), `KQVM_TRACE_GC`
(frames walked by the collector), `KQVM_TRACE_ACTORS` (actor messages and faults),
`KQVM_TRACE_DYNLIB` (loading of `.kqd` libraries), `KQVM_TRACE_FFI`.

### Exit code

| Situation | Exit | Message on stderr |
|---|---|---|
| `halt` of the root VM | the value of the slot passed to `halt` | |
| Return from the entry function | the returned value if its type is an integer, else 0 | |
| Heap exhausted | 1 | `kqvm: out of heap at opcode 0x.. in <function> at word N -- retry with a larger --heap-size` |
| Stack region or call stack exhausted | 1 | `kqvm: stack overflow at opcode 0x.. in <function> at word N -- an endless recursion, or retry with a larger --stack-size` |
| Native unknown to this VM | 1 | `kqvm: unknown native function 0x.... (in <function> at word N) -- this VM has no native with that id` |
| Exception nothing catches | 1 | `kqvm: <program>: uncaught <exception headline>` (`kqvm_cpu_exception_headline`), then the fault line |
| Invalid opcode or other fault | 1 | `kqvm: fault at opcode 0x.. in <function> at word N (<program>)` |
| Actor crash not absorbed by supervision | 1, even if the root stopped cleanly | `kqvm: fatal actor error (actor N): …` |
| Failure of a future never awaited | 1 if the root returned 0 | `kqvm: a future never awaited failed: …` (`kqvm_cpu_report_unawaited_failures`) |
| Load failure | 1 | `kqvm: <program>: <reason>` (`not a .kqx file`, `truncated`, `malformed RTTI section`…); different ABI identity: `kqvm: <program>: ABI mismatch: the file was built for X, this VM is Y` |
| Dependent library missing or import unresolved | 1 | `kqvm: dl_open '<name>.kqd': …` or `kqvm: <program>: the function '…' is exported by no library loaded` |

`<function>` is the name of the running function, `N` the index of the faulting word in
that function. The reason of a load failure comes from `kqvm_load_status_t`
([4](04-loading.md)).

A program compiled by `kqc` wraps `main` in an exception handler that prints the stack
trace (syscall `0xFE`, files and lines read from the DEBUG section). Only a hand-written
KQA program can reach the "exception without handler" fault.

## 1.6 Invariants to preserve

- **One source code for all the variants.** A behaviour specific to the debugger goes
  through the hooks of `debug.h`, never through a copy of an execution path.
- **A new source file is added to `CORE_SRC`** (`Makefile`) and to `KQVM_CORE_SOURCES`
  (`CMakeLists.txt`). All the variants derive from them: a list of sources copied by
  hand always ends up forgetting the last file added.
- **`all` stays the first real target of the `Makefile`.** `make` builds the first
  target it reads: a rule inserted above would silently change what `make` does.
- **Every binary depends on all the headers** (`KQVM_HEADERS`). The recipes compile
  directly from `.c` to the executable, without `.o`: without this dependency, changing
  a header would rebuild nothing.
- **`opcode.h` is not edited by hand**: edit `tools/gen_opcodes.py` and run it again
  (`--c-header`). The toolchain's table (`kqtc.format.opcode`) must say the same thing.
- **Every module initialisation call in `main.c` is guarded by its
  `KQVM_ENABLE_<MODULE>`**, and goes through `kqvm_modules_init` / `kqvm_modules_destroy`.
  An unguarded call prevents linking when the module is disabled.
- **A slot always carries the tag of what it holds.** A composite by value occupies its
  tag slot and its payload slots, declared in the locals table; a heap object that C
  code keeps in a slot is tagged with its type or `OBJREF`, never `address`, which the
  collector does not trace from a root ([02](02-memory.md), [11](11-garbage-collector.md)).

## 1.7 Where to go next

- **Discovering the VM**: [02 Memory](02-memory.md), [03 Types and RTTI](03-types-and-rtti.md),
  then [05 Execution](05-execution.md).
- **Following an instruction**: [04 Loading](04-loading.md) for the program's tables,
  [05](05-execution.md) for the loop, [06 Calls](06-calls.md) for windows and the call
  stack.
- **Working on managed memory**: [10](10-allocator.md), [11](11-garbage-collector.md),
  [12](12-compaction.md).
- **Validating a change**: [19 Tests](19-tests.md).
