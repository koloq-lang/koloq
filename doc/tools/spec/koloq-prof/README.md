# `koloq-prof` specification

**Status: written (beta, profile format version 1).** This specification
defines what `koloq-prof` does: the profiler of the Koloq toolchain. It runs a program on the
profiling build of the virtual machine, `kqvm-prof`, which writes a **profile file**;
`koloq-prof` reads that file back to print a report, annotate a source, compare two runs or
export to other tools. The user guide, appendix L, teaches the same tool by example; where
the two disagree, this specification is right.

The implementation is the native `koloq-prof` (`toolchain/tools/kqprof`) and the profiler's
hooks of the C VM (`vm/src/core/profile.c`, `include/kqvm/profile.h`), compiled only into
`kqvm-prof` (`KQVM_ENABLE_PROFILE=1`): the shipped `kqvm` contains none of them. `koloq profile`
(the `koloq` specification, 6.32) builds a package's program and runs it under `koloq-prof run`.
The VS Code extension reads the same profile file (chapter 5).

| # | Chapter | Status |
|---|---|---|
| 1 | [Concepts and conventions](01-concepts.md): what is measured, the two modes, the times, names, output and exit statuses, the tests | written |
| 2 | [Commands](02-commands.md): `run`, `report`, `diff`, `export`, `annotate`; `koloq profile` | written |
| 3 | [The profile file, format 1](03-profile-file.md): its keys, the calling context tree, threads, natives, opcodes, the timeline, source lines, the heap, the frozen region | written |
| 4 | [The profiling VM, `kqvm-prof`](04-profiling-vm.md): its variables, how it samples, lines, the heap and allocations, the frozen region, what it costs | written |
| 5 | [Editors](05-editors.md): what the VS Code extension shows from a profile, its commands and settings | written |

**What it covers.** Sampled by default, a JSON profile format of its own with exports to
other tools:

| What | Chapters |
|---|---|
| the calling context tree: inclusive and self times, natives and collections as frames, callers and callees | 1, 3.2 |
| a state per thread, exact with any number of workers, CPU time | 3.3, 3.4 |
| the profile file and the tool: `run`, `report`, `diff`, `export` (folded, speedscope, pprof, Chrome/Perfetto), the timeline | 2, 3 |
| the VS Code viewer, Profile Program, Compare Profiles | 5 |
| sampling, the default mode | 1.3, 4.2 |
| source lines (`report --lines`, `annotate`, the editors' margins); the heap's curve and its contents at the peak (`--heap`); sampled allocations; where the live objects were born; the frozen region and the sites of `freeze` | 2.2, 2.5, 3.7, 3.8, 3.9, 4.3, 4.4, 4.4 bis |
| `koloq profile`; each package's source root kept in the profile | 2.6, 3.7 |
| two profiles compared in VS Code; pprof with allocations and lines | 2.4, 5 |

Left out: the retention of the heap (who keeps an object alive, by dominators); where the
live objects at the peak were born answers the question in the cases seen.

Conventions are those of the other tool specifications ([README](../README.md)): *must*,
*must not*, *may* and *should* as in RFC 2119; every normative rule names the test that
checks it, or is marked *untested*.
