# 3. The profile file, format 1

**Status: written; format version 1, beta.**

The profile file (`.kqprof`) is the contract between the profiling VM that writes it
(chapter 4) and its readers: `koloq-prof` (chapter 2) and the editors (chapter 5).

## 3.0 The object

A JSON object, UTF-8. Every time is in nanoseconds of wall time (`time_unit`), a CPU time
being said so.

| Key | Type | Meaning |
|---|---|---|
| `format` | string | `"koloq-prof"` |
| `version` | integer | `1` |
| `program` | string | the program's path, as given to the VM |
| `vm` | string | the VM's version (`1.0.0+b1`) |
| `platform` | string | `macos-arm64`, `linux-x86_64`, `windows-x86_64`, … |
| `mode` | string | `"instrumented"` (every call counted) or `"sampled"` (the stacks sampled), 1.3 |
| `sample_period_ns` | integer | only in a sampled profile: its period |
| `alloc_sample_bytes` | integer | only in a sampled profile: the mean bytes between two allocation samples |
| `time_unit` | string | `"ns"` |
| `wall_ns` | integer | the run's wall time, from loading the program to the end; its windows' sum once one was paused (4.4 ter) |
| `native_cpu` | boolean | whether `natives[].cpu_ns` was measured |
| `functions` | array | the functions, by index (3.1) |
| `nodes` | array | the calling context tree (3.2) |
| `threads` | array | per thread (3.3) |
| `natives` | array | per native (3.4) |
| `opcodes` | array | per opcode (3.5) |
| `timeline_min_ns` | integer | only with a timeline: its threshold |
| `timeline` | array | only when recorded: the spans (3.6) |
| `source_roots` | object | when given (`koloq-prof run --source-root`, `koloq profile`): each package's source directory, by package name |
| `files` | array | sampled, with debug information: the source files (3.7) |
| `lines` | array | sampled, with debug information: the source lines (3.7) |
| `heap` | object | when a collection ran: the heap after each, and its peak (3.8) |
| `frozen` | object | when a `freeze` copied a value: the frozen region, its objects and the sites of `freeze` (3.9) |

1. A reader must refuse a file whose `format` is not `"koloq-prof"` and a `version` it does not
   know, saying which. *(tested by `P/report: not a profile (status 1)`, `P/report: a version 2
   file refused (status 1)`, `P/report: the version named`, `V/names without the module
   suffix; other versions and other files refused`)*
2. A reader must ignore keys it does not know: a later version 1 file may have more.
3. A reader must refuse a node whose function or parent is out of range (3.2 rule 1), and
   should refuse a line whose file is out of range (3.7). *(tested by `P/the file: read back`,
   `V/names without the module suffix; other versions and other files refused`, `V/a sampled
   profile's lines`)* *Deviation*: `koloq-prof` shows such a line's file as `?` instead of
   refusing the profile.

## 3.1 `functions`

Each: `{"name": string, "kind": "koloq" | "native" | "wait" | "gc"}`, and for a native
or a native's wait `"native_id": integer`. A Koloq function's name is its symbol (1.7); a native's
`[native 0x070D]` and its wait's `[wait 0x070D]` (sampled, 1.5), which readers name from
`native_id`; the VM's wait for a reply `[wait reply]` (kind `"wait"`, no `native_id`, 1.5); a collection's `[gc young]`, `[gc mature]`, `[gc old]`, `[gc full]` or
`[gc compact]` (1.5).

## 3.2 `nodes`

The calling context tree: each node is a function in the context of its callers. A node is
an array of seven integers:

```
[function, parent, self_ns, instructions, calls, allocations, allocated_bytes]
```

1. `function` is an index into `functions`, `parent` an index into `nodes`. Node 0 is the
   root, `[-1, -1, …]`; a stack's bottom frame (a program's `main`, an actor's message) is
   its child. A node's parent always comes before it.
2. Instrumented: `self_ns` is the time the frame was on top of its thread's stack;
   `instructions` those it executed; `calls` the times it was entered from its parent;
   `allocations` and `allocated_bytes` the heap allocations made while it was on top.
3. Sampled: `self_ns` is the sum of the weights of the samples that found this stack (4.2);
   `calls` the number of those samples; `instructions` 0; `allocations` and
   `allocated_bytes` the estimates of the allocation samples taken on this stack (4.4).
4. A native call and a collection are nodes too, children of the frame that made them; a
   Koloq function a native calls back is their child.
5. A function's self, inclusive and self+nat times, and a stack's time for a flame graph,
   are computed from the tree (1.4); a stack's time is its node's `self_ns`.

*(tested by `P/report: fib counted 57313 calls`, `P/export folded: the recursion's stacks`,
`P/run sampled: work sampled under from_b (three quarters of its time)`)*

## 3.3 `threads`

Each: `{"id", "charged_ns", "cpu_ns", "runs", "calls"}` -- the time charged to that thread's
nodes, its CPU time at the end of its last VM run, the VM runs it made (a message, or the
program's main), the calls it counted (sampled: its samples). A thread waiting for a message
is charged nothing (1.6).

## 3.4 `natives`

Each: `{"id", "calls", "ns", "cpu_ns"}` -- per native id, its calls and their wall time
(including what a native calls back), and their CPU time when `native_cpu` is true (`ns -
cpu_ns` is the time it waited: a read, a sleep, an actor's reply). Sampled: `calls` is still
exact, `ns` the native's sampled time, `cpu_ns` 0.

## 3.5 `opcodes`

Each: `{"name", "count"}`, the VM instructions executed, by opcode. Empty in a sampled
profile.

## 3.6 `timeline`

Recorded on demand (`koloq-prof run --timeline <us>`), in an instrumented profile only: every
frame that lasted at least `timeline_min_ns`, as an array of four integers:

```
[thread, function, start_ns, length_ns]
```

`thread` is a thread's `id` (3.3), `function` an index into `functions`, `start_ns` the
time from the run's start. A frame that encloses another starts before it and lasts
longer: the spans of a thread nest as its calls did. A finished actor message's frames end
with it. *(tested by `P/run --timeline: the timeline in the file`)*

## 3.7 `files`, `lines` and `source_roots`

In a sampled profile of a program with debug information (not `kqc --disable-debug`):

1. `files`: the source files its samples ran, each `{"path": string, "package": string}` --
   its path under its package's sources, as the program's DEBUG section names it, and that
   package (`""` when the section names none).
2. `lines`: an array of seven integers per source line,

   ```
   [file, line, self_ns, self_nat_ns, incl_ns, samples, alloc_bytes]
   ```

   `file` an index into `files`, `line` 1-based; `self_ns` the samples whose running Koloq
   code was on that line; `self_nat_ns` those and the natives and collections it was
   running; `incl_ns` the samples that had the line anywhere on their stack, once per
   sample; `samples` the count of the first; `alloc_bytes` the allocation samples whose
   running line it was (4.4).
3. Code without a line of its own (a runtime helper such as `__koloq_array_contains`)
   counts for the line that called it (4.3).
4. `source_roots`, when given, maps a package to the directory of its sources on the
   machine that ran the program: a reader finds a file at `<root>/<path>` (2.2 rule 5).
5. Absent in an instrumented profile.

*(tested by `P/lines: the files and lines in the file`, `T/profile:
test_profile_writes_a_sampled_profile_with_the_source_roots`)*

## 3.8 `heap`

Present when a collection ran, in both modes.

1. `collections`: after each collection, an array of six integers,

   ```
   [t_ns, thread, heap, kind, live_bytes, used_bytes]
   ```

   `t_ns` from the run's start; `thread` a thread's `id` (3.3); `heap` an index of the heaps
   seen (each actor has its own, the program's main one too); `kind` 0 young, 1 mature,
   2 old, 3 full, 4 compaction; `live_bytes` the payload bytes allocated less those freed --
   exact after an old or full collection, which sweeps every generation, an upper bound after
   a younger one, which leaves the older garbage; `used_bytes` the heap's high-water mark.
2. `peak`, when a collection of every generation walked the heap: the walk with the most
   live bytes, `{"t_ns", "thread", "heap", "live_bytes", "types"}`, `types` its live objects
   by heap type, `{"name", "objects", "bytes"}` (payload bytes), the most bytes first.
3. A type is named by the program's RTTI: a class or a struct by its name, an array's header
   `array<element>`, an array's elements `[<element> buffer]` (an enum's too: an enum value
   is no object), a string's bytes `[string]`.
4. In a sampled profile, `peak` has `sites` too: where the live objects the allocation
   samples took were born, `{"function", "file", "line", "bytes", "objects"}` -- the
   function and line that allocated them (`file` an index into `files`, -1 when the line is
   unknown), the bytes those samples stand for (an estimate of the live bytes born there),
   and the sampled objects found alive -- the most bytes first (4.4).
5. Without `koloq-prof run --heap`, only the collections the program made itself walk the heap:
   many programs never collect every generation, and then have no `peak`.

*(tested by `P/heap: the collections in the file`, `P/run --heap: the peak's types, the kept
boxes first`, `P/run --heap sampled: the boxes born at retained's append first`)*

## 3.9 `frozen`

Present when a `freeze` copied a value into the frozen region (the language's specification,
10.6), in both modes; absent when the program froze nothing.

1. `{"reserved_bytes", "used_bytes", "blocks", "bytes", "types", "sites"}`: the region's
   reserved size (`kqvm --frozen-size`); the bytes its blocks take, whole pages each; its
   blocks, one per `freeze` that copied; the payload bytes of the objects in them.
2. `types`: those objects by heap type, `{"name", "objects", "bytes"}`, named as the heap's
   (3.8 rule 3), the most bytes first. Nothing leaves the region: they are every object
   frozen during the run.
3. `sites`: where `freeze` ran, `{"function", "file", "line", "freezes", "bytes",
   "objects"}` -- the function and line that ran it (`file` an index into `files`, -1 and
   `line` 0 when the line is unknown: always in an instrumented profile), how many times it
   copied a value, and the payload bytes and objects of those copies -- the most bytes first.
   A module `val` frozen at its initialization is the site of its declaration.

*(tested by `P/frozen: the region in the file, 51 blocks`, `P/report --heap sampled:
build_table's freeze first, at its line`, `P/frozen: no region without a freeze`)*
