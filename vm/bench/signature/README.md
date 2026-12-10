# The signing bench

The measurements a platform's signature records, without Python in the chain measured:
shell, a measuring helper in C (`vm/tools/kqmeasure.c`) and Koloq programs. Python,
Lua and Java appear only as competitors, measured beside `kqvm`.

| | Measure | What |
|---|---|---|
| M1 | footprint | code and read-only data of `kqvm` (`kqmeasure --sections`: Mach-O, ELF, PE); per module with `--modules` (POSIX: `kqvm` rebuilt with each `KQVM_ENABLE_<MODULE>=0`) |
| M2 | memory | peak RSS, the largest of 3 runs: the floor (an empty `main`), `--heap-size`, the `cmp_*` programs, the bench programs, 1/10/50/200 actors |
| M3 | against other languages | the 7 `cmp_*` programs (`bench/programs/compare`) on `kqvm`, CPython, Lua 5.4, Java `-Xint` and JIT; best of the interleaved rounds; outputs identical |
| M4 | the tools | `kqc` on `toolchain/kqtc` and `std/encoding` (the sources at `--workload-rev`, by default the baseline's revision), `kqdis` on the `kqtc.kqs` each made: this toolchain against `--baseline-root`, a toolchain of the Koloq tree |
| M5 | actors and the collector | the round trip of an `await` (`bench_actor_ping`), `bench_gc`, a collection against a compaction (`bench_compact_pause`), fragmentation (`bench_frag_actor`) |
| M6 | profile | `kqprof run` of `kqc` compiling `encoding` on one worker, and its 15 functions of most self time |

## Running it

```sh
source <devenv>/koloq.source                      # the toolchain to measure, installed
vm/bench/signature/install_baseline.sh b31 ~/Dev/devenv/koloq_b31   # once, for M4
vm/bench/signature/signature.sh --out ~/signature-b32 \
    --baseline-root ~/Dev/devenv/koloq_b31 [--modules]
```

M4's work is the Koloq tree: a baseline is built from a revision of it (`install_baseline.sh`
refuses an earlier one, whose toolchain cannot compile `.kq` sources with its own standard
library), and the work defaults to that revision. A toolchain whose tools still have their
earlier names (`nxc`, `dnx`, `nvm`) is measured under those.

`--only M1,M3` takes some measures only; `--scale 1` the quick sizes of M3 (default 10,
the full sizes); `--rounds N` (default 3). Competitors are found on `PATH`, or named by
`PYTHON`, `LUA54`, `JAVA`, `JAVAC`; a missing one is skipped and the report says so.

It writes, in `--out`: `report.md` (the tables a signing dossier takes as they are),
`results.jsonl` (one measurement per line), `machine.txt`, `load.txt`, `kqc_encoding.kqprof`
and `kqc_encoding.txt` (the profile of M6), and `work/` (every program built, every output, every run's
result: what to look at when a row says it failed).

## Its rules

- It **refuses a busy machine**: above 0.40 load per core on POSIX, above 15 % processor
  use on Windows (no load average there); before M3 and M4 too. `--allow-loaded` measures
  anyway and says so.
- It **checks that a run completed** -- its exit status (0, or the checksum two bench
  programs end with: 61 for `bench_gc`, 252 for `bench_actor_ping`, computed from their
  sources) and, in M3, the same output on every runtime -- before reading its time or
  memory: a failed run looks fast and light.
- It **rebuilds every `.kqx`** it measures, with the toolchain measured.
- The peak memory is the child's own (`wait4` on POSIX; on Windows the largest private
  commit of any process the command started, through a job: a tool runs through its
  launcher).
- Ratios against CPython compare on one machine only: across machines, compare the times
  of `kqvm`.
