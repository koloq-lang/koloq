# 2. Commands

**Status: written.**

```
koloq-prof run [options] <program.kqx> [-- <program arguments>]
koloq-prof report [options] <profile.kqprof>
koloq-prof diff [--top <n>] [--sort incl|self] <before.kqprof> <after.kqprof>
koloq-prof export --format folded|speedscope|pprof|chrome [--lines] [-o|--output <file>] <profile.kqprof>
koloq-prof annotate [--source-root [<package>=]<dir>]... <profile.kqprof> [<source file>]
koloq-prof --version
```

| Section | Command | Purpose |
|---|---|---|
| 2.1 | `run` | run a program under the profiler, write its profile |
| 2.2 | `report` | print what a profile measured |
| 2.3 | `diff` | compare two profiles |
| 2.4 | `export` | write a profile for other tools |
| 2.5 | `annotate` | print a source file with its costs |
| 2.6 | `koloq profile` | build a package's program and run it under `run` |

`koloq-prof --version` prints `koloq-prof <version>`, the toolchain's (*tested by `P/--version: the
toolchain's`*).

`-o <file>` is another spelling of `--output <file>`, taken by `run` (2.1) and `export` (2.4).
Each command takes only the options its synopsis lists: another one is a refused command
line (1.8 rule 3), `<option> does not apply to <command>`, not an option ignored
*(`P/report -o: refused`, `P/diff --heap: refused`)*.

## 2.1 `run`

```
koloq-prof run [-o|--output <file>] [--period <us> | --instrument] [--alloc-bytes <n>] [--heap]
           [--source-root <package>=<dir>]... [--native-cpu] [--timeline <us>]
           [--vm-arg <arg>]... [-q|--quiet] [--top <n>] <program.kqx> [-- <arguments>]
```

Runs `<program.kqx>` on `kqvm-prof` (1.2) and writes its profile.

1. The first argument that is not an option of `run` is the program; everything after it
   is the program's (a `--` right after it is dropped).
2. The program is sampled (1.3) unless `--instrument`, `--native-cpu` or `--timeline` asks
   for every call. *(tested by `P/run sampled: the default is sampled`)*
3. The profile goes to `-o <file>`, else to `<program>.kqprof` in the current directory.
   *(tested by `P/run: the profile written`)*
4. The program's standard streams are its own; the report of 2.2 goes to the standard
   error, then the profile's path, unless `--quiet`. *(tested by `P/run: the program's own
   output`, `P/run: the report on stderr`, `P/run --quiet: no report`)*
5. The exit status is the program's. A program that leaves no profile (it did not start, or
   was killed) is said so, status 1 unless the program's is another. A program path that
   does not exist is a refused command line (1.8 rule 3), status 2, and nothing runs.
   *(tested by `P/run: exit status 0`; the missing program untested)*

| Option | Meaning |
|---|---|
| `-o <file>`, `--output <file>` | where the profile goes |
| `--period <us>` | sampled: microseconds between two samples (500; at least 10; not with what instruments) |
| `--alloc-bytes <n>` | sampled: the mean bytes allocated between two allocation samples (262144; at least 1024); refused with `--instrument`, `--native-cpu` or `--timeline` (`--alloc-bytes samples allocations: it does not go with …`) |
| `--instrument` | follow every call: exact calls, instructions and allocations |
| `--heap` | at each new peak of a heap's live bytes (a quarter above the last), a collection of every generation and a count of the live objects by type (3.8): exact contents, the run's time including those collections |
| `--source-root <package>=<dir>` | where a package's sources are, repeatable: kept in the profile (`source_roots`, 3.0), where readers look for that package's files (2.2). A value without a package name before its `=` (`<dir>`, `=<dir>`) is refused: `--source-root of run needs <package>=<dir>, not <value>` |
| `--native-cpu` | also measure each native's CPU time (two clock reads per native call); instruments |
| `--timeline <us>` | record every frame that lasted at least `<us>` microseconds (3.6); instruments |
| `--vm-arg <arg>` | an option for the VM (`--heap-size 2G`, `--workers 4`, `-l <dir>`), repeatable |
| `-q`, `--quiet` | no report |
| `--top <n>` | as `report --top` |

6. A period under 10 µs, `--period` with an option that instruments, and `--alloc-bytes`
   under 1024 are refused, status 2. *(tested by `P/run --period under 10 us refused (status
   2)`, `P/run --period with --instrument refused (status 2)`, `P/run --alloc-bytes under
   1024 refused (status 2)`)*

## 2.2 `report`

```
koloq-prof report [--top <n>] [--sort incl|self|instructions|alloc] [--focus <function>]
              [--lines | --heap] [--source-root [<package>=]<dir>]... <profile.kqprof>
```

1. The report prints, in order:
   - the head: the program, the VM's version, the platform, the mode (with its period when
     sampled), the wall time, the total counted (1.4), the instructions and calls counted
     (samples when sampled), the call contexts and functions;
     the time waited (1.5: a native's waits when sampled, the VM's waits for a reply) and its
     share of the total;
   - **the threads**: per thread the time charged to it, its CPU time, its runs, its calls
     (samples);
   - **the functions**, by inclusive time then by self time, `--top <n>` of them (25; 0:
     all), each with its inclusive time and share, self time, self+nat time (1.4), then
     instructions, calls and allocations (instrumented) or samples and allocated bytes
     (sampled); a wait (1.5) is not in the table by self time.
     `--sort incl|self|instructions|alloc` prints one table only; `alloc` sorts
     by the bytes allocated while the function was on top;
   - with `--focus <function>`: its callers and its callees, with the inclusive time of the
     calls;
   - the natives by name (1.5): time (with what they waited), calls, CPU time when measured;
   - the heap (3.8), when the profile has one: the collections by kind, each heap's largest
     and last live bytes (the largest heaps first), the live objects at the peak by type
     (their bytes, share and count, types of one name together) and, sampled, where they
     were born (by function and line, the bytes and the samples found alive);
   - the frozen region (3.9), when the program froze a value: its blocks, the bytes of its
     objects against the pages they take and the size reserved, its objects by type, and
     where `freeze` ran (by function and line, the times it ran, the bytes it copied);
   - the opcodes (instrumented).
   *(tested by `P/report: exit status 0`, `P/report: the callers of work`, `P/report --sort
   instructions: work first`, `P/report: the heap section in the full report`, `P/report
   --sort alloc: retained and garbage the first two`, `P/report: the frozen region in the full
   report, instrumented`)*
2. A sampled profile's report says so in its head, counts samples where an instrumented
   one counts calls, and has no instructions or opcodes (`--sort instructions` says so).
   The natives' calls are counted in both modes. *(tested by `P/run sampled: the report says
   so`, `P/run sampled: samples, not calls`, `P/report --sort instructions: a sampled profile
   counts none`)*
3. With `--heap`, the heap section alone, and the frozen region's when there is one,
   `--top <n>` of each table. Without a peak walked,
   it says that `koloq-prof run --heap` counts the live objects; an instrumented profile has no
   birthplaces, said so. *(tested by `P/run --heap: the peak's types, the kept boxes first`,
   `P/report --heap: the frozen region's types, the boxes first`, `P/report --heap:
   freeze_small's 50 freezes`,
   `P/run --heap sampled: the boxes born at retained's append first`, `P/run --heap
   --instrument: no birthplace, said so`)*
4. With `--lines`, the **source lines** of a sampled profile (3.7) instead: by self time
   (`--sort incl`: by inclusive time; `--sort alloc`: by allocated bytes), `--top <n>` of
   them, each with its self time, self+nat time, inclusive time, share, samples, allocated
   bytes, its file and line, and the line's text when the file is found. An instrumented
   profile has no lines, said so. *(tested by `P/report --lines: work's loop among the first
   three`, `P/report --lines --sort incl: from_b's call above from_a's`, `P/report --lines:
   the source text shown`, `P/report --lines --sort alloc: garbage's array literal among the
   first three`, `P/report --lines: an instrumented profile has none, said so`)*
5. A line's file is looked for, in order: under its package's root given on the command
   line (`--source-root <package>=<dir>`), under the one the profile keeps (`source_roots`),
   under each `--source-root <dir>`, then from the current directory. *(tested by
   `T/profile: test_profile_lines_show_each_package_source`)*

## 2.3 `diff`

1. Compares two profiles of the same program. The head line gives the totals first: the
   total counted (1.4) of each and their difference, then the instructions of each. Then,
   per function, matched by name, the self and inclusive times of each and their
   difference, sorted by the largest absolute difference of inclusive time (`--sort self`:
   of self time), `--top <n>` rows (25; 0: all); a function whose difference is zero is not
   listed. *(tested by `P/diff: exit status 0`, `P/diff: the instructions equal`)*
2. Comparing a sampled profile with an instrumented one is said so: instrumenting slows
   every call, so their times differ by more than the change. *(tested by `P/diff: a sampled
   and an instrumented profile told apart`)*
3. It says nothing of the cause: a run on a busy machine changes every time.

## 2.4 `export`

| Format | Output |
|---|---|
| `folded` | one line per stack, `main;compile;parse_expr 1234567` (self nanoseconds): `flamegraph.pl`, speedscope, Firefox Profiler, `inferno` |
| `speedscope` | speedscope's JSON file format (`"$schema": "https://www.speedscope.app/file-format-schema.json"`), one sampled profile whose weights are nanoseconds |
| `pprof` | pprof's `profile.proto`, gzipped (`go tool pprof`): one function and one location per profile function, one sample per call context with its stack (leaf first) and four values, `wall`/`nanoseconds` (the default sample type), `instructions`/`count`, `alloc_objects`/`count`, `alloc_space`/`bytes`. With `--lines`, a sampled profile's source lines as a flat profile (`go tool pprof -lines`): one function per file, one location per line, the values `self`/`nanoseconds` (the default), `self_nat`/`nanoseconds` and `alloc_space`/`bytes`. `-o` required (binary) |
| `chrome` | Chrome's Trace Event format, JSON (`chrome://tracing`, Perfetto): a complete event (`"ph": "X"`) per timeline span (3.6), on its thread, in microseconds, and a counter (`"ph": "C"`, `"heap <n> live bytes"`) per collection (3.8) |

1. `-o <file>` (`--output <file>`) writes to a file, else to the standard output.
2. `--lines` applies to `pprof` alone; with another format it is refused (`--lines applies to
   the pprof export only`, status 2).
3. `pprof` without `-o`, `pprof --lines` of a profile without source lines (an instrumented
   one), and `chrome` of a profile with neither a timeline nor a heap are refused, status 2. *(tested by `P/export
   pprof: refused without -o (status 2)`, `P/export pprof --lines: an instrumented profile
   refused (status 2)`, `P/export chrome: a profile without a timeline nor a heap refused
   (status 2)`)*

*(tested by `P/export folded: the recursion's stacks`, `P/export folded: a stack through two
callers`, `P/export speedscope: a valid sampled profile`, `P/export pprof: a gzip file`,
`P/export pprof: profile.proto's first field, sample_type`, `P/export pprof: the allocation
values (alloc_space)`, `P/export pprof --lines: a gzip file naming the lines' file`, `P/export
chrome: a valid trace`, `P/export chrome: the heap as counters, without a timeline`; the
pprof files also read by `go tool pprof` by hand)*

## 2.5 `annotate`

1. Prints a source file of a sampled profile with each line's costs in the margin: its self
   time, self+nat time and inclusive time, then the line number and its text.
2. `<source file>` is one of the profile's files: its path, the end of its path, or its
   name; without it, the file with the most self+nat time.
3. Its source is found as for `report --lines` (2.2 rule 5); when it is not, only the lines
   with a cost are printed.
4. A file the profile does not have is refused, status 1.

*(tested by `P/annotate: the source with its costs`, `P/annotate: a file the profile has not
refused (status 1)`)*

## 2.6 `koloq profile`

`koloq profile` builds a package's program as `koloq run` does and runs it under `koloq-prof
run`, the profile in `<target>/<profile>/<package>.kqprof`, each package's source root passed as
`--source-root`. It is specified with `koloq`'s commands: the `koloq` specification, 6.32.
*(tested by `T/profile`)*
