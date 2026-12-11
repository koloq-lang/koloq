# 1. Concepts and conventions

**Status: written.**

## 1.1 What is measured

`koloq-prof` tells where a Koloq program spends its time and its memory:

1. **by call stack**: each function in the context of its callers (the calling context
   tree, 3.2), from which the views by function are computed (1.4);
2. **by native and by collection**: a call to a native and a collection of the heap are
   frames of their own on the stack that made them (1.5);
3. **by source line**, in a sampled profile of a program with debug information (3.7);
4. **the heap**: its live bytes after each collection, and at its peak the live objects by
   type and where they were born (3.8);
5. **the allocations**: by stack and by line (exactly when instrumented, sampled otherwise);
6. **per thread**: the time charged to each worker, its CPU time (3.3);
7. **by opcode**, when instrumented (3.5); **over time**, as a timeline of the frames that
   lasted a threshold, when asked (3.6).

## 1.2 The profiling VM and the shipped VM

1. The program runs on `kqvm-prof`: the C VM built with the profiler's hooks
   (`KQVM_ENABLE_PROFILE=1`). It takes the same options as `kqvm` and runs the same programs
   with the same results; only its speed differs (4.5).
2. The shipped `kqvm` must contain none of the hooks: a program run with `kqvm` pays nothing
   for the profiler. *(tested by the gate's step 4, "release kqvm unchanged by the debug
   seams", at every check level)*
3. `koloq-prof` finds `kqvm-prof` beside itself, else on `PATH`; both are installed in the
   toolchain's `bin` (`build/build.sh kqvm` installs `kqvm-prof`, `build.sh tools`
   installs `koloq-prof`).

## 1.3 Two modes

1. **Sampled** (the default of `koloq-prof run`): every period (500 µs) the VM looks at the
   stack it runs and charges it the time since its last look (4.2). The program runs at
   about its own speed; times are estimates, good for what takes many samples and noise for
   a function or a line of a few (at 500 µs, 20 samples are 10 ms). Calls are not counted:
   a node's count is its samples. Allocations are sampled (4.4).
2. **Instrumented** (`--instrument`): every call, instruction and allocation is followed
   and counted exactly. The program runs about twice as slowly, and a function of many
   short calls looks costlier than it is, each call paying the counting.
3. A timeline (`--timeline`) and the natives' CPU time (`--native-cpu`) need every call
   followed: they instrument.
4. A profile says which mode made it (`mode`, 3.0); readers show the samples of a sampled
   profile where they show the calls of an instrumented one.

Sample to find where the time goes; instrument to count calls and instructions; time a
change on plain `kqvm` runs.

## 1.4 Inclusive, self, self+nat

From the calling context tree (3.2):

1. a function's **self** time is the time its own code was on top of a stack: the sum of
   its nodes' self times;
2. its **inclusive** time is its self time and that of everything it called, counted
   **once per stack**: the sum over its nodes that have no ancestor of the same function
   (a recursive function is not counted again at each level);
3. its **self+nat** time is its self time and that of the natives and collections it ran
   itself (their frames directly under it): a function slow because it calls a slow native
   shows it there, its self time staying small. A native's **wait** (1.5) is not in it:
   waiting is not work;
4. the **total** is the sum of every node's self time, every thread's (1.6).

*(tested by `P/report: fib counted 57313 calls`, `P/report: work called twice`, and
`V/the views are koloq-prof report's`)*

## 1.5 Natives and collections as frames

1. A native call is a frame `[native <name>]` above the function that called it, named by
   readers from the toolchain's catalog of natives (`kqtc.format.natives`: `sys_sleep`,
   `actor_await_all`); the profile carries its id only, and a native the catalog does not
   know is shown by it, `[native 0x<id>]` (four hexadecimal digits). A Koloq function it
   calls back runs above it.
2. **Sampled**, a native's sample is split by the thread's CPU time over its interval:
   what the thread spent working stays the native's self time; what it spent
   waiting (a sleep, an await, a read, a process) is a frame `[wait <name>]` above the native.
   A wait under one sampling period is not split off: the clocks' noise or a preemption.
   A wait is in its callers' inclusive time, not in any self+nat time (1.4) nor in a
   line's self+nat time, and `report` gives the total waited in its head. Under Windows the
   thread's CPU time is counted in the system's ticks (about 15.6 ms): a native's split
   there is coarser. Instrumented, a native has no wait frame: `--native-cpu` measures its
   CPU time.
3. A thread that blocks for a reply outside a native (the root's `await` of an actor, a
   call) runs no instruction: the interval is a frame `[wait reply]` above the function that
   waits, sampled or instrumented, with the same rules as a native's wait -- in its callers'
   inclusive time, not in any self+nat time nor in the table by self time, in the head's
   total waited: a function that awaits its workers does not look busy.
4. A collection is a frame `[gc young]`, `[gc mature]`, `[gc old]`, `[gc full]` or
   `[gc compact]` above what triggered it.

*(tested by `P/report: a collection as a frame`, `P/report: a native as a frame, named from the
catalog`, `P/wait: the sleep under its native, named`, `P/wait: out of time_sleep's self+nat`,
`P/wait reply: under main, named`, `P/wait reply: out of main's self (under 50 ms of the wait)`,
`P/wait reply: a frame when instrumented`)*

## 1.6 Threads and actors

1. Each worker thread keeps its own measures; they are merged when the program ends, so a
   program with any number of workers is measured exactly.
2. A thread waiting for a message is charged nothing: the time between two of its runs is
   no function's.
3. Each actor has its own heap: the heap is measured per heap (3.8).

## 1.7 Names

1. A function is named in the profile as the program's symbols name it: a Koloq
   function's symbol carries its class, its method and the module suffix the compiler adds
   (`Lexer@_next_s436056f9d6`).
2. Readers show names without the suffix (`Lexer@_next`); `--focus` takes either form.
3. A source file is named by its path under its package's sources and by its package
   (3.7): two packages may each have a `main.kq`.

*(tested by `V/names without the module suffix`)*

## 1.8 Output and exit statuses

1. `koloq-prof run` leaves the program's standard streams to the program: its standard output
   is the program's alone; its report goes to the standard error. Its exit status is the
   program's (2.1).
2. `export` writes to the standard output, or to `-o <file>` (2.4); `report`, `diff` and
   `annotate` write to the standard output.
3. A command line `koloq-prof` refuses, an empty one included, is said on the standard error
   with the usage, status 2; `--help` (`-h`, `help`) prints the usage on the standard
   output, status 0, and so does `koloq-prof <command> --help` (or `-h`) for that command's
   line, the option written before the command's first operand; a file that is not a profile, or of another version, or that cannot
   be read, status 1.

*(tested by `P/an unknown command (status 2)`, `P/run --help: the command's usage (status 0)`, `P/report: not a profile (status 1)`,
`P/report: a version 2 file refused (status 1)`)*

## 1.9 Tests

Tests named `P/…` are the checks of `toolchain/tests/prof/run_kqprof_checks.sh` (the native
suite's stage `koloq-prof`), by their name, on `shapes.kq`, a program of known shape: a
recursion (`fib(22)`, 57 313 calls), a function called from two places (`work`, from
`from_a` and `from_b`, a third and two thirds of its time), allocations for young
collections (`garbage`), and 20 000 objects kept while more are made (`retained`). Tests
named `T/…` are in `tests/pkg/` (`koloq profile`); tests named `V/…` are the extension's
(`src/test/suite/profile.test.ts`, `testExplorer.test.ts` of the repository `vscode-koloq`). A check on
a sampled profile asks what a sampling reliably shows -- an order with a margin -- never an
exact time.
