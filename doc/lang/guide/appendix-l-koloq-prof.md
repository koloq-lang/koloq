# Appendix L — koloq-prof (Profiling a Program)

> **Status (2026-11-07):** beta — `run` (sampled by default, or instrumented), `report`,
> `diff`, a timeline, the source lines (`report --lines`, `annotate`), the heap (its curve, its
> contents at the peak with `--heap`, where they were born, the frozen region), the allocations sampled by function
> and line, `export` to folded stacks, speedscope, pprof and Chrome/Perfetto, and the VS Code
> viewer with its costs in the margin, tested by
> `toolchain/tests/prof/`. The specification is
> [`doc/tools/spec/koloq-prof/`](../../tools/spec/koloq-prof/README.md).

**koloq-prof** tells you where a program spends its time: which functions, called from where,
and how much of it goes to natives (input/output, text, maps…) and to the garbage collector.
It is installed with the other tools in `$KOLOQ_STD_BIN`, beside `kqvm-prof`, the virtual
machine it runs programs on.

## L.1 Profiling a run

```sh
kqc app.kq -d . --kqx app.kqx
koloq-prof run app.kqx -- --input data.txt
```

The program runs as with `kqvm`: its output is its own, and `koloq-prof run` ends with its exit
status. It is **sampled**: every 500 µs the virtual machine looks at what it is running and
charges the time since its last look to that stack. The program runs at about its own speed,
and the times are estimates — good ones for what takes many samples, noise for a function
of a few. It writes a profile, `app.kqprof`, and prints its report on the standard error:

```
=== functions by self time ===
   incl_ms   share    self_ms   self+nat    samples   alloc_kb  function
      74.0   1.75%       74.0       74.0        148          0  nxtc_driver_invalid_utf8_line
      82.8   1.96%       67.5       74.0        135          0  nxtc_frontend_lexer_Lexer@_word
```

`--period 100` samples every 100 µs: more samples for a short program, a little more cost.

To count every call instead, **instrument** the run:

```sh
koloq-prof run --instrument app.kqx
```

```
=== functions by inclusive time ===
   incl_ms   share    self_ms   self+nat   instructions      calls     allocs   alloc_kb  function
      33.6 100.00%        0.2        0.4             30          1          9          0  main
      21.1  62.81%       21.1       21.1        4000008          2          0          0  work
      15.0  44.75%        0.0        0.0              3          1          0          0  from_b
       6.0  17.88%        6.0        6.0         257906      57313          0          0  fib
```

- **incl** — the time of the function and of everything it called. A recursive function is
  counted once per stack: `fib`'s 57 313 calls make 6 ms, not the sum of every level.
- **self** — the time in the function's own code.
- **self+nat** — its own code plus the natives and collections it ran itself: a function
  slow because it calls `text.find` on long strings shows here, its self time staying small.
- **calls**, **instructions**, **allocs** — counted exactly, not estimated, when instrumented;
  a sampled profile has **samples** instead, and no instructions or allocations.

Natives and collections are frames of their own in the report, natives by name:
`[native text_find]`, `[gc young]`. In a sampled profile, the time a native spends waiting (a
sleep, an await, a read) is a frame of its own above it, `[wait sys_sleep]`: it is not the
native's work, the report leaves it out of the self time and gives the total waited in its
head. A program whose actors run on several workers is profiled as it runs: each
worker is counted apart, and the time a worker waits for a message is no function's.

Give the virtual machine its options with `--vm-arg` (`--vm-arg --heap-size --vm-arg 2G`),
the profile another name with `--out`, and add `--native-cpu` to see how much of a native's
time was spent waiting (a read, a sleep, an actor's reply) rather than working.

## L.1 bis Profiling a package

In a package (a `koloq.toml`), let `koloq` build and run the program for you:

```sh
koloq profile --release -- --input data.txt
```

It builds the program as `koloq run` would, runs it under `koloq-prof run` (the options above:
`--instrument`, `--period`, `--heap`, `--alloc-bytes`, `--timeline`, `--native-cpu`, `--quiet`,
`--out`) and writes `target/release/<package>.kqprof`. The profile also keeps where each
package's sources are, so `koloq-prof report --lines` and `koloq-prof annotate` find every file, the
dependencies' too, from anywhere. Profile `--release`: the default build is not optimized.

A test is profiled the same way: `koloq test --prof [<filter>]` runs each test under
`koloq-prof run`, one at a time, and writes its profile to
`target/<profile>/test-profiles/<name>.kqprof`, its path printed after the test's line:

```sh
koloq test --release --prof --instrument parser
```

## L.2 Reading a profile again

```sh
koloq-prof report app.kqprof --top 40
koloq-prof report app.kqprof --focus parse_expr
```

`--sort` orders the functions by `incl`, `self`, `instructions` (an instrumented profile) or `alloc`.
`--focus` shows who calls a function and what it calls, with the time of those calls — the
question a report raises most often: *why* is this function called so much? Names are shown
without the suffix the compiler adds to a module's symbols, and `--focus` takes either form.

## L.2 bis Which lines

A sampled profile also knows the source lines its samples ran:

```sh
koloq-prof report --lines --top 20 app.kqprof
koloq-prof annotate app.kqprof                     # the file with the most time, costs in the margin
koloq-prof annotate app.kqprof parser/expr.kq
```

```
=== source lines by self time ===
   self_ms   self+nat    incl_ms   share    samples   alloc_kb  line
      36.0       41.5       41.5   0.86%         72          0  frontend/lexer/lexer.kq:451  if self._keywords.contains(word) {
      28.1      106.3      106.3   0.67%         56          0  string.kq:133  return str_find_native(str, value, start, end)
```

To find where the memory goes, sort by the bytes allocated (sampled every 256 KB,
`koloq-prof run --alloc-bytes <n>` for finer):

```sh
koloq-prof report --sort alloc app.kqprof          # the functions
koloq-prof report --lines --sort alloc app.kqprof  # the lines
```

```
=== functions by allocated bytes ===
   incl_ms   share    self_ms   self+nat    samples   alloc_kb  function
      50.1   1.18%       50.1       50.1        100      37164  __koloq_array_extend
      55.6   1.31%        7.0        7.0         14      36795  encoding_binary_BinaryWriter@put_bytes
      68.5   1.62%       40.6       68.5         78      23808  nxtc_frontend_ast_Ast@children
```

**self** is the line's own code, **self+nat** with the natives and collections it ran (here
`str_find_native`'s time belongs to line 133), **incl** everything called from the line. A
file is named by its path in its package; when its source is not under the current
directory, give the package's directory with `--source-root` (repeatable). The program needs
its debug information (not `kqc --disable-debug`), and the profile must be sampled: an
instrumented one has no lines.

## L.2 ter The heap

Every profile follows the heap: after each collection, how many bytes live on each heap (each
actor has its own). To see *what* lives at the peak, ask for it:

```sh
koloq-prof run --heap app.kqx
koloq-prof report --heap app.kqprof
```

```
=== live objects at the peak: 12.41 MB at 1.636 s, heap 11 (thread 1) ===
        mb   share      objects  type
      3.87  31.15%          218  [int32 buffer]
      1.55  12.45%           93  [string buffer]
      1.49  12.03%        30134  [string]
      0.90   7.27%          444  array<__koloq_map_entry>
```

`--heap` makes the profiler collect every generation each time a heap's live bytes pass their
last peak by a quarter, then count the live objects by type: exact contents, for a little more
time in the collector. `array<T>` is an array's header, `[T buffer]` its elements, whatever
`T` is (a struct or a variant too): one object, however many elements it holds. `[string]` is
a string's bytes. A sampled profile (the default) also says where those objects were born:

```
=== where the live objects at the peak were born (sampled: each sample stands for the bytes between two) ===
        mb   share      samples  function  line
      1.02   7.37%            2  encoding_binary_BinaryReader@create  binary/binary.kq:336
      0.78   5.67%            3  nxtc_format_sections_SectionBlock@init  format/sections/sections.kq:84
```

Each allocation sample stands for the bytes allocated between two: a site of few samples is a
rough estimate (`--alloc-bytes` takes more samples). `koloq-prof export --format chrome` draws each heap's live bytes as a counter
track in Perfetto, beside the timeline when one was recorded.

A program that freezes values ([chapter 139](139-frozen-values.md)) has a frozen region beside its heaps, in every
profile; `report --heap` and the full report show it:

```
=== frozen region ===
51 blocks: 0.09 MB of objects in 0.95 MB of pages, of 64.00 MB reserved (kqvm --frozen-size)
(each freeze takes whole pages: many small ones fill the region faster than their bytes)

        mb   share      objects  type
      0.06  71.43%         2001  Box
      0.02  25.40%         2000  [string]
      0.00   3.11%           50  array<int64>

=== where the values were frozen ===
        mb   share      freezes  function  line
      0.08  96.89%            1  build_table  freezes.kq:28
      0.00   3.11%           50  freeze_small  freezes.kq:33
```

Each `freeze` takes whole pages of the region: fifty small ones above take ten times the
pages of their bytes. Freeze one table built once rather than many small values.

## L.3 Comparing two runs

```sh
koloq-prof run --out before.kqprof app.kqx
# ... change the program ...
kqc app.kq -d . --kqx app.kqx
koloq-prof run --out after.kqprof app.kqx
koloq-prof diff before.kqprof after.kqprof
```

`diff` lists the functions whose time changed most. Compare runs made the same way, on a
quiet machine: a busy machine changes every time, which the instructions count — equal for
the same work — helps to see.

## L.4 Flame graphs

```sh
koloq-prof export --format speedscope -o app.speedscope.json app.kqprof
koloq-prof export --format folded -o app.folded app.kqprof
```

Open the first in [speedscope](https://www.speedscope.app/); give the second to
`flamegraph.pl` or `inferno-flamegraph`. For Go's tools:

```sh
koloq-prof export --format pprof -o app.pb.gz app.kqprof
go tool pprof -http=:8080 app.pb.gz
```

The pprof file has the allocations too (`-sample_index=alloc_space`); `--lines` writes the
source lines instead, for `go tool pprof -top -lines app.lines.pb.gz`.

## L.4 bis In VS Code

The Koloq extension opens a `.kqprof` file in its profile viewer: the functions (sorted by
any column, filtered by name; a click shows a function's callers and callees, its name leads
to its definition), a flame graph that zooms on a click, and the timeline when one was
recorded. **Koloq: Profile Program** runs `koloq profile` on the package's program (its member and
run arguments; the `release` build unless `koloq.profile.release` is off) and opens the profile;
on a `.kqx` in the explorer it profiles that file. **Koloq: Compare Profiles** opens the second
of two profiles compared with the first: a Compare tab (each function's inclusive and self
times before and after, the largest change first) and, for a sampled profile, each line's
change in the margin (`Δ +2.0 ms`). The settings `koloq.profile.mode` (`sampled` or `instrumented`),
`koloq.profile.samplePeriodMicroseconds`, `koloq.profile.allocBytes`, `koloq.profile.heap`,
`koloq.profile.timelineMicroseconds` and `koloq.profile.nativeCpu` give `run` its `--instrument`,
`--period`, `--alloc-bytes`, `--heap`, `--timeline` and `--native-cpu`.
A sampled profile opened in the viewer also puts its costs in the **margin** of the editors:
at the end of each line it ran, its self time (and its natives') and its inclusive time, the
hottest lines highlighted and marked in the scroll bar, the details in the hover.
**Koloq: Hide Profile Costs** takes them away.

## L.5 A timeline

```sh
koloq-prof run --timeline 1000 --out app.kqprof app.kqx
koloq-prof export --format chrome -o app.trace.json app.kqprof
```

A timeline follows every call: it instruments the run (as `--native-cpu` does).
`--timeline 1000` records every call that lasted at least a millisecond, with its thread:
open the file in [Perfetto](https://ui.perfetto.dev) or `chrome://tracing` to see what each
worker did when — an actor busy while the others wait, a collection in the middle of a phase.
A smaller threshold shows more and makes the profile larger.

## L.6 What it costs

Sampled, a program runs about 10 % slower than with `kqvm`. Instrumented, every call is
counted: it runs about twice as slowly, keeps one entry per distinct call stack (a compiler
building a library: about 80 MB more), and a function of many short calls looks costlier
than it is, since each call pays the counting. Sample to find where the time goes;
instrument to count calls and instructions; time the program itself with `kqvm`.
