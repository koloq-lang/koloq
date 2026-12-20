# 19. Tests and verification

> **In short.** The VM is verified at three levels. The **C unit tests** isolate one
> mechanism. The **conformance sweep** compiles and runs the Koloq programs of the
> repository's suites and compares their output with a reference. The **stress binaries**
> replay this sweep while forcing collections and compactions at any moment, or under
> sanitizers; the four variants are compared with **a single** baseline. The **gate**
> `tests/run_verification.sh` chains everything, with DAP conformance and the check of the
> debug seams. The full regression is `tests/run_checks.sh`: the toolchain's native suite,
> then the gate, on a frozen copy of the tree. None of this requires Python.

| | |
|---|---|
| **Code** | `tests/run_checks.sh`, `tests/run_verification.sh`, `tests/lib/snapshot.sh` (root of the Koloq repository); `vm/Makefile`, `vm/tests/*.c`, `vm/tests/kqvm_test_support.h`; `vm/CMakeLists.txt`, `vm/tests/CMakeLists.txt`; `toolchain/tools/kqsweep` (engine `toolchain/kqtc/check`), `vm/bench/sweep_baseline.json` (and `sweep_baseline_windows*.json`); `vm/tools/check_release_seams.sh`, `strip_debug_seams.sh`; `toolchain/tests/run_tests.sh`, `toolchain/tests/asm/run_kqa_checks.sh`; `tests/dap/run_dap_sessions.sh` |
| **Prerequisites** | [11 Garbage collector](11-garbage-collector.md), [12 Compaction](12-compaction.md), to understand what the stress binaries look for |

---

## 19.1 Overview

```mermaid
flowchart TB
    RC["tests/run_checks.sh<br/>(full regression)"] --> SNAP["copy of the tree<br/>tests/lib/snapshot.sh"]
    SNAP --> NS["native suite<br/>toolchain/tests/run_tests.sh"]
    SNAP --> G["gate<br/>tests/run_verification.sh"]
    G --> U["1. C unit tests"]
    G --> S["2. four sweeps<br/>koloq sweep, one baseline"]
    G --> D["3. DAP sessions"]
    G --> SE["4. debug seams"]
    S --> R1["bin/kqvm"]
    S --> R2["bin/kqvm_gcstress"]
    S --> R3["bin/kqvm_asan"]
    S --> R4["bin/kqvm_compactstress"]
```

**The command to run before delivering a change**:

```sh
tests/run_checks.sh --targeted > checks.log 2>&1
```

(run in the background by the tool that drives it, never with a shell `&`: the children of
a `&` ignore SIGINT, which some cases test).

`run_checks.sh` has three levels: `--targeted` (N1, what the changes since the last green
check concern), `--step` (N2, what is not pushed yet) and no option (N3, everything). The
`koloq-checks` skill of the Koloq repository says which one to run when. It does four things.

1. **It copies the tree** (`kq_snapshot_exec`): `rsync` of the tree, without `.git`, and of
   the standard library into a directory reused from one run to the next
   (`KOLOQ_GATE_SNAPSHOT`, by default under `TMPDIR`). Everything runs in the copy, with
   its compiler, its tools and its VMs. The working tree can keep changing: the result is
   that of the tree at launch time. Only one verification at a time per copy.
2. **It checks the environment**: the installed tools are not older than their sources
   (`build/kqc_choice.sh`, otherwise it stops at once), the version each tool reports
   is that of `VERSION` (`build/version.sh check`), the development environment script
   is sound (`tests/devenv/check_devenv.sh`).
3. **It runs the native suite** (`toolchain/tests/run_tests.sh`, which receives
   `--changed` at levels N1 and N2, and the stage names) then **the gate**
   (`run_verification.sh --level n1|n2|n3`).
4. **It ends with one verdict line per part.** For the native suite, that is its exit code.
   The gate prints; `run_checks.sh` searches its output for failure patterns (`KO`,
   `FAILED`, `ko=N`, `N change(s)`, `DIFFERS`, a case that changes status). If it finds
   none, it writes `gate: no failure reported -- check the counts above against the
   expected ones`: the counts remain to be compared (19.6). The exit code is 0 if
   everything passes, 1 for a failure of the native suite, 2 of the gate (version and
   environment included), 3 of both. A green N1 or N2 records the verified state
   (`refs/koloq/last-check`): the next N1 counts its changes from it.

**What the native suite proves for the VM.** It builds `kqtc.kqs` and the native tools
(compiler, assembler, linker, disassembler, package manager written in Koloq), which all
run on the C VM, then checks each part of the toolchain against its frozen references
(bytecode, tokens, diagnostics, disassembly, loading errors) and its tests, in independent
stages (`run_tests.sh --list` names them: `unit`, `kqa`, `compiled`, `corediag`, `pkgcli`,
`coderef`, `tokref`, `apis`, `docref`, `selfhost`, `reloc`, `lsp`). These tools are large
Koloq programs: running them exercises the VM far beyond the test programs.

Two stages touch the VM directly. **`kqa`** (`toolchain/tests/asm/run_kqa_checks.sh`)
assembles each KQA program of `tests/vm/kqa/programs` with `kqa`, links it with `kql`, runs
it on `bin/kqvm` and compares its output with its `.ref` and its exit code with its `.exit`
(0 without a file); then each object is disassembled by `kqdis` and reassembled, and must
give back the same bytes. **`compiled`** does the same for the compiled programs of
`tests/lang/compiled`.

Almost every command beyond `make` requires `KOLOQ_STD_BIN` and `KOLOQ_STD_LIB` (the
`koloq-env` skill), and `$KOLOQ_STD_BIN` on the `PATH`. The gate refuses to start without
them.

## 19.2 C unit tests

One binary per subsystem. Each file `tests/test_xxx.c` has a `main()` that calls a series
of `test_…()` functions; each one builds its state by hand (`kqvm_mem_t`, RTTI table,
`kqvm_cpu_t`, and for the VM a `kqvm_prog_t` whose functions have their words, their K[] and
their tables) and checks with `assert` or with a failure counter. A failure returns a
non-zero exit code. `tests/kqvm_test_support.h` provides portable temporary files and
directories.

| Area | Binaries |
|---|---|
| Base | `test_pal`, `test_poller` (the PAL poller: ready and one-shot, write, wake from another thread, deadline, removal, the peer's end, 200 sockets), `test_value`, `test_rtti_facts`, `test_mem_shared` |
| VM | `test_vm_core` (scalar families: moves, arithmetic, comparisons, jumps, calls, on programs built in memory with `KQVM_ABC`/`KQVM_ABX`/`KQVM_ASBX`), `test_vm_objects` (objects, fields, structs by value, arrays, strings, globals, natives through the adapter), `test_vm_exceptions` (`try` table, unwinding, `EXC`, `finally`), `test_vm_views` (views of model B of multiple inheritance), `test_vm_modules` (modules and function references, [17](17-libraries.md)), `test_vm_loader` (`.kqx` files written in memory, refusals included) |
| Managed memory | `test_gc`, `test_gc_trace`, `test_gc_roots`, `test_gc_sweep`, `test_gc_collect`, `test_gc_compact`, `test_gc_wiring`, `test_vm_gc` (the roots of a VM: frame slots by their tag, declared composites), `test_frozen` (the frozen region's blocks: pages opened, sealed, refused once it is full) |
| Actors | `test_actor`, `test_vm_actors`, `test_vm_actors_sched`, `test_vm_actors_timers`, `test_vm_actors_pool`, `test_vm_actors_supervision`, `test_vm_actors_hooks` |
| Streams and nodes | `test_vm_streams` (`stream<T>`: `SYIELD`, `SNEXT`, cancelling), `test_frames` (the frames of a link between nodes), `test_link` (a link between two nodes over local sockets), `test_vm_proxies` (references to actors of another node), `test_vm_remote` (calls between two nodes) |
| Instrumented variants | `test_vm_gc_stress`, `test_vm_objects_stress` (`KQVM_GC_STRESS=64`); `test_vm_gc_compactstress`, `test_vm_objects_compactstress`, `test_vm_views_compactstress` (plus `KQVM_GC_COMPACT_STRESS=128`); `test_vm_gc_asan`, `test_vm_objects_asan` (ASan + UBSan, both stresses and `KQVM_HEAP_VALIDATE`) |

`make test` builds and runs these 39 binaries. `make tsan2` builds under ThreadSanitizer,
in `bin/tsan2/`, the five threaded actor tests (`sched`, `timers`, `pool`, `supervision`,
`hooks`) and runs them; it is an on-demand target. The VM tests use no `.kqx` file: they
build a `kqvm_prog_t` in memory (except `test_vm_loader`, which writes the bytes of a
file).

**Two build systems, the same source list.**

| | Makefile | CMake |
|---|---|---|
| Run | `make -C vm test` | `cmake -S vm -B <dir> && cmake --build <dir> && ctest --test-dir <dir>` |
| Options | `-std=c99 -O2 -flto -Wall -Wextra -Wpedantic` | C99, `Debug` type by default, `-Wall -Wextra -Wpedantic` (`/W4` under MSVC) |
| Sources | `CORE_SRC` | `KQVM_CORE_SOURCES` (+ options `KQVM_ENABLE_REGEX`, `_FFI`, `_CRYPTO`, `_NET`, `_NET_TLS`) |
| Tests | the 39 of `make test` | `tests/CMakeLists.txt`: the base, managed memory and `test_actor` (plus the Windows launcher); not the `test_vm_*` tests |
| Used by | the gate, the sweeps, the benchmarks | IDEs and the Windows gate (`tests/run_verification_windows.sh`) |

`make` alone builds only `bin/kqvm` and `bin/kqvm-dbg`.

**No object file, hence no learned dependency.** Each recipe compiles `.c` files into an
executable in one command. Each binary depends explicitly on all the headers
`include/kqvm/*.h` (`KQVM_HEADERS`): changing a header rebuilds everything.

**Zero warnings, in both builds.** A build that succeeds can hide warnings in a long log:
look for them in the output.

> **Trap.** The directory `vm/build/` contains `build.sh` (installation of
> `bin/kqvm` into `KOLOQ_STD_BIN`). Do not use it as a CMake build directory.

## 19.3 Adding a test or a source file

**A new test binary** touches four places:

1. `tests/test_xxx.c`, with its `main()`.
2. `Makefile`: a rule, on the model of the others,
   ```make
   bin/test_xxx: tests/test_xxx.c $(PAL_SRC) $(CORE_SRC) $(KQVM_HEADERS)
   	@mkdir -p bin
   	$(CC) $(CFLAGS) -o $@ $(filter-out %.h,$^) $(LDFLAGS)
   ```
   then `bin/test_xxx` in the prerequisites of `test:` **and** `./bin/test_xxx` in its
   recipe.
3. `tests/CMakeLists.txt`: `add_executable`, `target_link_libraries(... PRIVATE kqvm_core)`,
   `add_test`.
4. `tests/run_verification.sh`: the expected number of C tests, printed at step 1
   (`expected: ok=32 ko=0`).

**A new source file** goes into `CORE_SRC` (Makefile) **and** into `KQVM_CORE_SOURCES`
(`CMakeLists.txt`). The tools that build their own binary ask make for the list
(`make print-CORE_SRC`, the `print-%` target): `run_bench.py` follows without doing
anything.

A **KQA program** is added to the corpus `tests/vm/kqa/programs` with its `.ref` and, if it
does not exit with 0, its `.exit`; a file `<name>.lib*.kqa` is linked with it as an object,
a `<name>.kqs.kqa` as a static library (`run_kqa_checks.sh`). It is the most direct way to
test an instruction: the VM runs it without going through the compiler.

Prefer a new binary to adding to a file that grows without end.

## 19.4 The conformance sweep: `koloq sweep`

`koloq sweep` (`toolchain/tools/kqsweep` in the Koloq repository, on the `kqtc.check`
engine; specification `doc/tools/spec/test-cases.md`) discovers every `.kq` program that
has a `.ref` reference, and the cases that a directory's `cases.toml` describes:

- `tests/lang/modules/<module>/programs/*.kq`, references in `../references/`;
- `tests/vm/lang/programs/*.kq`, references in `tests/vm/lang/references/`;
- `tests/vm/cases/programs/` (the `kqvm` command line, `runtime.toml`, actors);
- `tests/lang/regression/programs/` (regressions of the language and the compiler).

A `[[case]]` of `cases.toml` gives a program what more it asks for: arguments,
environment, standard input, a server started before it, a built C library, an expected
compilation refusal with its message. A **programmed test** (modules `test` and
`test.fixture`) checks itself and passes if it exits with code 0.

```mermaid
flowchart LR
    D["discovery:<br/>.kq with .ref"] --> L["local libraries:<br/>.kqs or .kqd"]
    L --> C["kqc → .kqx"]
    C --> X["requested VM,<br/>from the program's directory"]
    X --> ST["status"]
    ST --> CMP{"identical<br/>to the baseline?"}
    BL["baseline: sweep_baseline.json<br/>(sweep_baseline_windows.json on Windows)"] --> CMP
    CMP -->|"yes for all"| OK["vs baseline: 0 change(s)"]
    CMP -->|no| CH["list: id, old → new status"]
```

A program that imports a library whose source is next to it has it built first: as a
`.kqs`, or as a `.kqd` if the suite builds it that way (the VM then receives `-l`). The
list comes from the `import` lines and from the suites themselves, not from a table kept
separately.

| Status | Meaning |
|---|---|
| `PASS` | identical standard output (or what the case expects: code, text, refusal), no sanitizer report on stderr |
| `MISMATCH` | execution finished, different output |
| `FAULT` | non-zero exit code, VM fault or sanitizer report |
| `COMPILE_FAIL` | `kqc` failed, or a local library could not be built |
| `TIMEOUT` | compilation over 120 s or execution over 30 s |
| `ERROR` | engine problem (missing binary…) |

**One baseline for all variants.** `vm/bench/sweep_baseline.json` gives the status of
each case (1,614, all `PASS`), and the production binary as well as its instrumented
variants (`kqvm_gcstress`, `kqvm_asan`, `kqvm_compactstress`) must reach it: a case that
passes in production and fails under stress is a defect, not an accepted difference. On
Windows, `koloq sweep` takes `sweep_baseline_windows.json`.

| Option | Effect |
|---|---|
| `--vm PATH` | binary to run (default `vm/bin/kqvm`) |
| `--vm-args ARGS` | VM options placed before the program |
| `--env VAR=VAL` | environment variable for the VM, for example `ASAN_OPTIONS=detect_leaks=0` |
| `--build-dir DIR` | compiles once in `DIR` and reuses the `.kqx` files for the following runs |
| `--run-timeout S` | maximum duration of one execution (30 s by default; 120 s for the instrumented variants) |
| `--suite DIR` | the cases of `DIR/programs` only, without a baseline, exit code 1 if a case does not pass (`tests/pkg`) |
| `--baseline FILE` | compares with another baseline |
| `--update-baseline` | rewrites the baseline, after an intended change |
| `-o, --output FILE` | detailed results in JSON (default `sweep_results.json` in the current directory) |
| `--workers N` | parallelism (8 by default) |

The sweep spends most of its time **compiling**. `--build-dir` avoids recompiling for each
variant. Empty this directory as soon as the compiler, the optimizer or the standard
library changes, and after fixing a program that did not compile (a build refusal is kept
too).

`koloq sweep` does not exit with an error when a status changes (except with `--suite`):
**read** the line `=== vs baseline …: N change(s) ===`, the lines `<id>: BEFORE -> AFTER`
that follow it, and the program total of the summary.

> **Trap.** Never rebuild `bin/kqvm` during a sweep, nor run time measurements at the same
> time: the harness invokes the binary for each program.

## 19.5 The stress binaries

All are built from the same sources as `bin/kqvm` (`src/main.c`, `PAL_SRC`, `CORE_SRC`),
with other compilation options. Apart from `bin/kqvm`, none is built by `make` or
`make test`: they are on-demand targets (`make -C vm bin/kqvm_gcstress`…).

| Binary | Options | What it makes visible | Gate |
|---|---|---|---|
| `bin/kqvm` | `-O2 -flto` | the production binary, the point of comparison for the others | yes |
| `bin/kqvm_gcstress` | `-DKQVM_GC_STRESS=64`: a young collection every 64 allocations | a missing root becomes an object freed under the program ([11](11-garbage-collector.md)) | yes |
| `bin/kqvm_asan` | `-O1 -g`, ASan + UBSan | out-of-bounds accesses, undefined behaviour | yes, with `ASAN_OPTIONS=detect_leaks=0` |
| `bin/kqvm_compactstress` | `-DKQVM_GC_COMPACT_STRESS=128`: a compaction due every 128 allocations, run between two instructions, in `NEXT()` (`COMPACT_IF_DUE`), outside a nested call and suspended collections | a pointer that compaction forgets to fix, an offset kept in C across an allocation ([12](12-compaction.md)) | yes |
| `bin/kqvm_tsan` | `-O1 -g`, ThreadSanitizer | a race between the threads of the scheduler, the timers, the debugger | no, on demand |
| `bin/kqvm_asan_gcstress` | ASan + UBSan + `KQVM_GC_STRESS=64` | a block freed by mistake is named, instead of a SIGSEGV in the sweeping | no, on demand |
| `bin/kqvm_asan_compactstress` | ASan + UBSan + `KQVM_GC_STRESS=64` + `KQVM_GC_COMPACT_STRESS=128` + `KQVM_HEAP_VALIDATE` | the same for compaction, with validation of the heap's structure | no, on demand (slow) |

`KQVM_HEAP_VALIDATE` (`src/core/memory.c`) enables three checks. `kqvm_heap_validate` walks
the heap then each free list and reports the **first** inconsistency; removing a block from
a free list checks that the block is really in it; a table of block starts
(`block_starts`) makes it possible to check each mark. An allocator corruption is thus
found at the moment it happens, not when the collector's sweeping meets it much later. In
the tracer, the option also names what the marking was following when a typed reference is
not the start of an object.

The ASan variants compile with `-O1 -g` without LTO: the sanitizers' reports need the
frames. To build and run by hand:

```sh
make -C vm bin/kqvm_asan_compactstress
koloq sweep --vm vm/bin/kqvm_asan_compactstress --run-timeout 120 \
    --env ASAN_OPTIONS=detect_leaks=0
```

On macOS, a TSan binary that finds a race stops with `abort` (code -6): that is the report,
not a separate crash.

## 19.6 The gate: `tests/run_verification.sh`

Run from the root of the Koloq repository, environment activated. `--snapshot` runs it on a
copy of the tree, like `run_checks.sh`. `--level n1|n2` runs only the steps that the
changed files concern (`tests/lib/changes.sh` sorts them by area: the VM, the compiler, the
standard library, the DAP sessions…); `n3`, the default, runs everything. A skipped step
says so (`level n1: skipped -- …`). Each step prints its duration (`[time]`).

| Step | What it does | What it proves | To read |
|---|---|---|---|
| 1. C tests | `make bin/kqvm` and, if the VM has changed, `bin/kqvm_gcstress bin/kqvm_asan bin/kqvm_compactstress` (a failure stops the gate); then `make -j8 test` and runs each `bin/test_*` | each isolated mechanism holds, on binaries rebuilt from the tested tree | `C tests ok=32 ko=0` |
| 2. Sweeps ×4 | `koloq sweep` four times, a common `--build-dir` (details below) | no program or case changes status, on any variant | `0 change(s)` on all four |
| 3. DAP sessions | builds `bin/kqvm-dbg`, replays its frozen sessions (`tests/dap/run_dap_sessions.sh`, [18.13](18-debugger.md#1813-dap-conformance-bench)) | the DAP server answers like its recorded sessions, by content | `dap sessions: ok=… ko=0` |
| 4. Debug seams | `vm/tools/check_release_seams.sh` ([18.11](18-debugger.md#1811-production-kqvm-identical-proven)) | `bin/kqvm` rebuilt without any hook call is byte-identical: the debugger costs nothing in production | `identical` |

**The four sweeps**, all against `sweep_baseline.json`:

| Sweep | Command | What it proves |
|---|---|---|
| release | `koloq sweep` | the behaviour of the production binary |
| gcstress | `--vm bin/kqvm_gcstress --run-timeout 120` | no root is missing when a collection falls every 64 allocations |
| asan | `--vm bin/kqvm_asan --env ASAN_OPTIONS=detect_leaks=0 --run-timeout 120` | no out-of-bounds access or undefined behaviour in the VM's C code |
| compactstress | `--vm bin/kqvm_compactstress --run-timeout 120` | no pointer is forgotten when the heap is compacted every 128 allocations |

A sweep that gives no comparison line writes `FAILED: the sweep gave no result`: it
compared nothing, which must not be read as a success.

**Execution order.** The seams start in the background as soon as step 1 ends; the sweeps
then the DAP sessions run in the foreground. Nothing, after step 1, rebuilds a binary that
another step runs.

**The gate prints, it does not judge.** It exits with an error only if `bin/kqvm` (or a
requested stress variant) does not build: it then stops at step 1, since everything else
would grade the previous binary. A failed build of the C tests writes
`(C test build: FAILED)`; if `bin/kqvm-dbg` does not build, the DAP tests are **not** run,
for the same reason.

**Read the counts, not only the verdicts.** Each step prints, next to its result, the
expected count (`expected: …`): the values are in the script, which is authoritative. A
count that **drops** without a failure (programs or artefacts that are no longer compared)
goes unnoticed if one looks only at "0 change(s)": also read the summary total of each
sweep.

**`--quick`** builds `bin/kqvm` and `bin/kqvm-dbg` then replays only the DAP sessions. It is
enough for a change that touches only the debugger. The full gate is still due as soon as
the VM changes.

> **Why step 1 builds all the binaries.** The `bin/test_*` files and the stress binaries
> are files on disk: running them as they are grades what was compiled last time.
> `make test` builds neither `bin/kqvm` nor the stress binaries, and `koloq sweep` runs the
> path it is given. Without this build, a green gate could measure a binary older than the
> tested change.

## 19.7 Which test to run for what you change

| You change… | While working | Before delivering |
|---|---|---|
| an opcode, `cpu.c` | `test_vm_core`, `test_vm_objects`, a program of `tests/vm/kqa/programs` (`kqa` stage), `kqvm` sweep | `run_checks.sh` |
| the loader (`program.c`, `loader.c`), `opcode.h` | `test_vm_loader`, `kqa` stage, `kqvm` sweep | `run_checks.sh` |
| dynamic libraries, modules | `test_vm_modules`, the `dynlib*` and `reflect*` cases of the sweep | `run_checks.sh` |
| the allocator, the tracer, the roots | `test_gc*`, `test_vm_gc*`, `kqvm_gcstress` sweep | `run_checks.sh`, then `kqvm_asan_gcstress` |
| compaction | `test_gc_compact`, `test_vm_*_compactstress`, `kqvm_compactstress` sweep | `run_checks.sh`, then `kqvm_asan_compactstress` |
| a native module | `kqvm` sweep (the `modules/<module>/*` cases) | `run_checks.sh` |
| actors, the scheduler | `test_actor`, `test_vm_actors*`, `make tsan2`, `kqvm_asan` sweep | `run_checks.sh`, then `kqvm_tsan` on the actor cases |
| the debugger only | `tests/dap/run_dap_sessions.sh` | `run_verification.sh --quick` |
| an added source file | `make` **and** CMake build, without warnings | `run_checks.sh` |
| the compiler, the linker, the native toolchain | `toolchain/tests/run_tests.sh --changed` | `run_checks.sh` |
| performance | `bench/ab_compare.py` | `run_checks.sh` (statuses must not move) |

After an **intended** change of behaviour, rerun the release sweep with
`--update-baseline` (and `-o` to a work file, so as not to overwrite a
`sweep_results.json` of the current directory) and deliver the modified baseline with the
change; the stress variants must reach the same baseline.

> **Trap.** After a gate run on a copy (`run_checks.sh`, `--snapshot`), the stress binaries
> of the working tree have not been rebuilt: the copy's were. Rebuild `bin/kqvm_*stress`
> before running a sweep by hand in the tree.

## 19.8 Benchmarks

Benchmarks measure speed, not correctness, but a wrong result counts as a failure there:
each tool checks the exit codes, and compares the outputs when it compares two VMs.

- **`bench/ab_compare.py`** builds `bin/kqvm` from two revisions of the repository (a git
  revision, or `WORKTREE` for the working tree), compiles each program **once** with the
  environment's toolchain, then runs the same `.kqx` on both VMs alternately (A, B, then B,
  A, at each round): a drift of the machine weighs on both sides. It reports, per program,
  the median of the time, of the cycles and of the retired instructions when the platform
  gives them (`/usr/bin/time -l` on macOS), and the spread of each side.
- **`bench/run_bench.py`** measures one C VM (built with `make`'s file list, or `--kqvm`) on
  the `bench_*` programs: the minimum and median of several runs, each program's exit code
  (its result) checked; the latency of an actor message, the pause of the collector and of
  the compaction; with `--compare-python`, the pairs of `compare/` against CPython.
- `ab_compare.py` and `profile_real.py` reuse the build functions of
  `bench/run_bench.py`.
- The programs are in `bench/programs/` (`bench_fib`, `bench_gc`, `bench_actor_ping`,
  `bench_compact_pause`, `bench_frag_actor`, …, and the pairs of `compare/`).

**Idle machine.** A loaded machine distorts the times and the ratios between them: measure
only when nothing else runs, neither sweep nor build. Never time `kqvm-dbg` nor a stress
variant.

## 19.9 Invariants to preserve

- **The Makefile and CMake list the same sources.** A file forgotten in one breaks the
  other build without breaking local development.
- **All variants of the sweep reach the same baseline**, and the baseline is updated only
  after an intended and explained change.
- **The stress binaries derive from `CORE_SRC`.** Never build them with a hand-typed
  command with its own file list: it ends up missing the last added file.
- **Never grade a binary without rebuilding it.** Every step that runs a binary builds it
  first, or skips its tests if the build fails.
- **Never modify the tree under a running verification**: it would grade a mix of two
  states. Run on a copy (`run_checks.sh`, `--snapshot`).
- **A C test builds the state it needs** and does not depend on another test binary.
- **The expected count printed by the gate** is updated in the same change as what
  modifies it.
- **A verdict without a count is worth nothing**: every new step prints how many cases it
  compared.
