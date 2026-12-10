# 4. The profiling VM, `kqvm-prof`

**Status: written.**

`kqvm-prof` is the C VM with the profiler's hooks (1.2). `koloq-prof run` starts it with the
variables below; they are also for direct use.

## 4.1 Its variables

| Variable | `koloq-prof run` | Meaning |
|---|---|---|
| `KQVM_PROFILE_JSON=<file>` | `--output` | write the profile file (chapter 3) there |
| `KQVM_PROFILE_MODE=sampled` | the default | sample (4.2); without it `kqvm-prof` instruments every call |
| `KQVM_PROFILE_PERIOD_US=<us>` | `--period` | the sampling period (500; at least 10) |
| `KQVM_PROFILE_ALLOC_BYTES=<n>` | `--alloc-bytes` | the mean bytes between two allocation samples (262144; at least 1024) |
| `KQVM_PROFILE_HEAP=1` | `--heap` | a collection of every generation at each new heap peak (4.4) |
| `KQVM_PROFILE_SOURCE_ROOTS` | `--source-root` | `<package>=<dir>` lines, written into the profile as `source_roots` (3.7) |
| `KQVM_PROFILE_TIMELINE=<us>` | `--timeline` | record the timeline (3.6) |
| `KQVM_PROFILE_CPU=1` | `--native-cpu` | measure each native's CPU time |
| `KQVM_PROFILE_OUT=<file>` | the null device | the text report, on the standard error otherwise |
| `KQVM_PROFILE_TOP=<n>` | | the text report's rows (0: all) |
| `KQVM_PROFILE_CALLERS=<function>` | | the text report: that function's callers and callees |
| `KQVM_PROFILE_STACKS=<file>` | | the folded stacks |
| `KQVM_PROFILE_NGRAMS=1` | | the text report: pairs of consecutive opcodes |
| `KQVM_PROFILE_START=paused` | | count nothing until a window opens (4.4 ter) |

1. `kqvm-prof` always writes a text report at the end of the run (to the standard error, or
   `KQVM_PROFILE_OUT`), and the profile file when `KQVM_PROFILE_JSON` is set.
2. Unlike `koloq-prof run`, `kqvm-prof` instruments unless `KQVM_PROFILE_MODE=sampled`.

## 4.2 Sampling

1. The interpreter counts down 256 instructions, in a local of its dispatch loop, between
   two looks at the clock; at each look, when a period has passed since the last sample, it
   takes one: its real stack (the frames of `vm->calls` and the running function) is charged
   the time since the last sample on its thread.
2. The end of a native call and of a collection is a look too. A period that ended before
   the native began is its caller's: the caller is charged until the native began, the
   native the rest; otherwise the native (or collection) is charged the interval. A native's
   end is far more frequent than the interpreter's look, and charging it the whole interval
   gave a native of 3 million short calls four times its share.
3. A thread that starts running, or runs again after a wait, starts a new interval: its
   wait is no one's.
4. The profiler's clock is `CLOCK_UPTIME_RAW` on macOS (8 ns a read), the monotonic clock
   elsewhere.

*(tested by `P/run sampled: work sampled under from_b (three quarters of its time)`; checked
by hand against an instrumented profile of `kqc`: the inclusive shares
agree, 57.7 % against 57.6 %)*

## 4.3 Source lines

1. Each sample also charges the source lines of its stack (3.7): the word of each frame (a
   caller's call, the running instruction) looked up once in its module's line table (the
   program's DEBUG section, a dynamic library's own), then cached.
2. A line entry that begins before the running function is another function's: code
   without a line of its own (a runtime helper) has none, and its time goes to the line that
   called it.
3. Each line is charged a sample's inclusive time once, however often it is on the stack.

## 4.4 The heap and allocations

1. After every collection, in both modes, the heap's curve gains a point (3.8 rule 1).
2. After a collection of every generation whose live bytes pass the peak so far, the heap
   is walked and its live objects counted by type: the new peak.
3. With `KQVM_PROFILE_HEAP=1`, a younger collection whose live bytes pass the last peak by a
   quarter (or the first collection) is followed at once by a collection of every
   generation, so that the walk counts only what lives.
4. Sampled, each CPU (each actor's) counts down the bytes it allocates; at zero, the
   allocating stack and line are charged an allocation sample, and the next interval is
   drawn at random from half to one and a half of `alloc_sample_bytes` (a fixed interval
   aliases with a loop's allocations: one type was sampled 539 times for 8 of another
   allocated as often). A sample stands for the interval, or for the allocation's size when
   larger; the allocations it stands for are the interval over that size.
5. The object an allocation sample takes is marked in its header (a bit of `gc_survived`
   that only `kqvm-prof` reserves) and its birthplace kept -- its function, its line, the
   bytes the sample stands for. A block freed and allocated again gets a fresh header, without
   the mark; a compaction moves the mark with the object and the profiler follows it. The
   peak's walk charges each birthplace the marked objects it finds alive (3.8 rule 4).

*(tested by `P/run --heap: the peak's types, the kept boxes first`, `P/report --sort alloc:
retained and garbage the first two`, `P/run --heap sampled: the boxes born at retained's
append first`; the marks followed through 547 forced compactions, and the profiler's tables
clean under AddressSanitizer, by hand)*

## 4.4 bis The frozen region

1. Each `freeze` that copies a value, once its block is sealed, walks that block -- its
   objects laid from its start -- and adds them to the region's types (3.9 rule 2), with the
   region's numbers at that moment.
2. Its site is the Koloq function that ran the `freeze` native, past the runtime's helpers;
   sampled, with its line too, as an allocation sample's. A `freeze` that copies nothing (a
   number, a value already frozen) is not counted.
3. It costs a walk of what was copied, which the copy itself already cost twice: `freeze` is
   rare.

*(tested by `P/frozen: the region in the file, 51 blocks`, `P/report --heap sampled:
build_table's freeze first, at its line`)*

## 4.4 ter A window, and the end asked for

A node of diagnosis profiles an actor while it is there, not the node itself. The VM's part:

1. **The window.** Under `KQVM_PROFILE_START=paused`, `kqvm-prof` counts nothing from the
   start. `lang.actor.__profile_resume()` opens a window: everything is counted from then
   on, as in a whole run. `lang.actor.__profile_pause()` closes it. A window can open again;
   each thread starts each window with the stack the VM holds at that moment. These two
   natives are internal: the host's runtime calls them when the actor arrives and when it
   leaves. Outside `kqvm-prof` they do nothing. Without `KQVM_PROFILE_START`, the run starts
   counted, and the two natives pause and resume it all the same. Once a pause was asked
   for, `wall_ns` (3.0) is the windows' sum.
2. **The end asked for.** A SIGTERM, or a CTRL_BREAK under Windows, writes the profile and the
   report as at the end of a run, then ends the process with the status 143: the agent stops
   the node once its time is over. A program that handles SIGTERM itself (`os.signal`) takes
   it over.

*(tested by `P/window: inside counted`, `P/window: before and after not counted`,
`P/window: started as usual, before counted, after not`, `P/SIGTERM: the status 143`,
`P/SIGTERM: the profile written, inside counted`; CTRL_BREAK untested here, the Windows
pass)*

## 4.5 What it costs

1. **Sampled**: about 10 % of the plain run's time -- `kqc` compiling a library with one
   worker, 2.45 s against 2.21 s on macOS arm64, alternated runs -- and 2 MB more memory. The
   count down in the dispatch loop is most of it.
2. **Instrumented**: about twice the plain run's time, and one calling context tree per
   thread (the same `kqc`: 1.2 million contexts for 25 million calls, about 80 MB more).
3. `--heap` adds the collections it asks for; `--native-cpu` two clock reads per native
   call.

*untested* (measurements by hand).
