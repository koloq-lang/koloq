#!/usr/bin/env python3
"""
Throughput benchmark: C99 `kqvm` vs. the Python reference VM.

Every runtime feature has a cost on the hot paths (GC barriers, actor
scheduling, blocking-region checks, ...). Re-run this after a change
that touches one to see what it costs: this script exists so that the
measurement has a real, comparable baseline to start from instead of
being invented cold.

What it measures: wall-clock time to run each programs/bench_* file to
completion, on both VMs, several times, reporting min and median.
Benchmarks are either hand-written KQA (bench_*.kqa, assembled+linked
via kqa/kql -- isolate one specific opcode family/dispatch pattern
each) or real Koloq source (bench_*.kq, compiled via kqc -- goes
through the real compiler's own register allocation, so it's the more
representative "is this VM fast enough to actually use" number;
bench_fib.kq in particular is a deeply recursive, call-heavy program,
the single most common complaint pattern against the Python VM). Exit
codes are cross-checked between the two VMs on every run (a
correctness regression is a louder problem than a speed one, and this
script would otherwise happily report a "fast" but wrong build).

Usage (from anywhere; paths are resolved relative to this file):
    # with the Koloq environment active (kqa/kql/kqvm on PATH):
    python3 vm/bench/run_bench.py

Options:
    --runs N          timed repetitions per VM per benchmark (default 5)
    --c99-cflags OPT  override the C99 build's optimization flags (default '-O2 -flto',
                      kept in sync with vm/Makefile's own CFLAGS)
    --keep-build       don't delete the temporary build/assembly directory
    --kqvm PATH       measure this already-built C99 kqvm instead of building one; needed
                      under Windows, where the build is CMake + MSVC, not make + cc
                      (vm/build/win/kqvm.exe)
"""
import argparse
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

BENCH_DIR = Path(__file__).resolve().parent
C99_DIR = BENCH_DIR.parent
REPO_ROOT = C99_DIR.parent.parent
PROGRAMS_DIR = BENCH_DIR / "programs"


def load_makefile_sources_and_ldflags():
    """Reads PAL_SRC/CORE_SRC/LDFLAGS straight out of vm/Makefile
    instead of duplicating that file list here -- a hand-copied list goes
    stale silently the moment a source file is added to the Makefile
    without this script being updated too, and the link then breaks with
    dozens of missing symbols. Asking the Makefile directly means
    there is only ONE place this file list can ever live.
    """
    var_values = {}
    for var in ("PAL_SRC", "CORE_SRC", "LDFLAGS", "KQVM_EXTERN_CFLAGS"):
        r = subprocess.run(["make", "-s", "-C", str(C99_DIR), f"print-{var}"],
                           capture_output=True, text=True)
        if r.returncode != 0:
            die(f"`make print-{var}` failed in {C99_DIR}:\n{r.stderr}")
        var_values[var] = r.stdout.split()
    sources = ["src/main.c"] + var_values["PAL_SRC"] + var_values["CORE_SRC"]
    return sources, var_values["LDFLAGS"], var_values["KQVM_EXTERN_CFLAGS"]

# name -> (extra CLI args for BOTH VMs, e.g. a bigger heap for the array
# benchmark's growth path; both default to a 1 MiB heap otherwise).
BENCHMARKS = {
    "bench_fib": [],
    # Two more benchmark dimensions: actor message round-trip
    # latency (send-schedule-dispatch-reply through the real scheduler,
    # not a plain function call) and throughput/GC-pause under
    # sustained allocation pressure (this one ALSO prints its own
    # VM-measured lang.gc.stats().gc_time_total directly to stdout --
    # see this script's own final report section below, which reads it
    # back rather than just timing the whole process wall-clock).
    "bench_actor_ping": [],
    "bench_gc": [],
}

# Kept in sync with bench_actor_ping.kq's own loop bound.
ACTOR_PING_COUNT = 3000

# --compare-python: the same program written once in Koloq (programs/compare/cmp_<x>.kq, its
# `__N__` substituted at compile time) and once natively for CPython
# (programs/compare/cmp_<x>.py). Unlike BENCHMARKS above -- the same .kqx on
# both VMs -- this measures against the yardstick the track is held to:
# kqvm / native python, < 1.0 on every element. Sizes chosen so CPython takes
# ~0.1-0.7s each; each run passes --heap-size 512M (string/map need it).
COMPARE_DIR = PROGRAMS_DIR / "compare"
COMPARE = {
    "fib": 27,
    "loop": 5_000_000,
    "class": 500_000,
    "array": 1_000_000,
    "string": 1_000_000,
    "map": 300_000,
    "struct": 300_000,  # R3 step 0: by-value composites through registers
}


def build_compare_kqx(element: str, n: int, build_dir: Path) -> Path:
    """Substitutes N into programs/compare/cmp_{element}.kq and compiles it
    via kqc, with the same cwd-relative invocation build_kqx uses."""
    name = f"cmp_{element}_{n}"
    src = (COMPARE_DIR / f"cmp_{element}.kq").read_text().replace("__N__", str(n))
    (build_dir / f"{name}.kq").write_text(src)
    r = subprocess.run(
        ["kqc", f"{name}.kq", "--kqx", f"{name}.kqx"],
        capture_output=True, text=True, cwd=str(build_dir),
    )
    if r.returncode != 0:
        die(f"kqc failed for {name}:\n{r.stdout}\n{r.stderr}")
    for cand in (build_dir / "output" / f"{name}.kqx", build_dir / f"{name}.kqx"):
        if cand.exists():
            return cand
    die(f"kqc reported success for {name} but produced no .kqx")


def die(msg):
    print(f"error: {msg}", file=sys.stderr)
    sys.exit(1)


# A benchmark taken on a busy machine is not a slow number, it is a WRONG one,
# and it does not announce itself. On 2026-09-29 the same six rows read 3-4x
# slower on BOTH sides (fib 25.5ms -> 110.7ms for kqvm, 28.1ms -> 119.0ms for
# CPython) because an unrelated application was using half the CPU. The RATIOS
# survived -- which is exactly why it is dangerous: the table looks plausible,
# and only the absolute columns (the timings themselves, the ratio against
# the `kqvm` on PATH, and the per-message latency) are silently
# wrong. Twice the same day a loaded measurement nearly got recorded as a
# regression.
#
# So this refuses to run rather than letting a human notice. The load is
# sampled BEFORE and AFTER, because a job that starts halfway through is the
# case a single up-front check misses.
LOAD_PER_CORE_LIMIT = 0.40


def cpu_count():
    try:
        return max(1, os.cpu_count() or 1)
    except Exception:
        return 1


def load_per_core():
    """1-minute load average per core, or None where it cannot be read."""
    try:
        return os.getloadavg()[0] / cpu_count()
    except (OSError, AttributeError):
        return None


def check_machine_is_idle(allow_loaded, when):
    lpc = load_per_core()
    if lpc is None:
        print(f"  load: unavailable on this platform -- timings unverified ({when})")
        return
    print(f"  load: {lpc:.2f} per core ({when})")
    if lpc <= LOAD_PER_CORE_LIMIT or allow_loaded:
        if lpc > LOAD_PER_CORE_LIMIT:
            print(f"  WARNING: above {LOAD_PER_CORE_LIMIT:.2f}, kept only because "
                  "--allow-loaded was given. The ratios may hold; the absolute "
                  "milliseconds do NOT.")
        return
    die(f"machine is busy: 1-minute load is {lpc:.2f} per core, limit "
        f"{LOAD_PER_CORE_LIMIT:.2f} ({when}).\n"
        "Absolute timings taken here would be wrong by a factor of 3-4 while still "
        "LOOKING plausible, because contention scales both sides alike.\n"
        "Close what is running and re-run, or pass --allow-loaded if you only need "
        "the kqvm/python RATIOS and will not quote the milliseconds.")


def check_toolchain():
    for tool in ("kqa", "kql", "kqc", "kqvm"):
        if shutil.which(tool) is None:
            die(
                f"'{tool}' not found on PATH. Source the Koloq Python toolchain "
                "environment first (see this script's own docstring)."
            )


def build_c99_binary(build_dir: Path, cflags: str) -> Path:
    binary = build_dir / "kqvm_bench"
    sources, ldflags, extern_cflags = load_makefile_sources_and_ldflags()
    cmd = (
        ["cc", "-std=c99"]
        + cflags.split()
        + ["-Wall", "-Wextra", "-Wpedantic", "-I", str(C99_DIR / "include")]
        # the third-party include paths, expanded by make -- without them this
        # build stops at `pcre2.h: No such file or directory`
        + extern_cflags
        + ["-o", str(binary)]
        + [str(C99_DIR / src) for src in sources]
        + ldflags
    )
    # cwd=C99_DIR: the flags make hands back are relative to the Makefile's own
    # directory (`-isystem third_party/blake3`, `bin/libblake3.a`), so running
    # this compile from anywhere else fails on `blake3.h: file not found`. The
    # SOURCES are absolute, so the cwd costs nothing else.
    result = subprocess.run(cmd, capture_output=True, text=True, cwd=str(C99_DIR))
    if result.returncode != 0:
        die(f"C99 build failed:\n{result.stdout}\n{result.stderr}")
    return binary


# Kept in sync with bench_compact_pause.kq's own __N__ placeholder: how many
# items each of its four rounds keeps alive before the heap is collected and
# then compacted.
COMPACT_PAUSE_ITEMS = 20000


def build_kqx_from_local(name: str, build_dir: Path) -> Path:
    """build_kqx for a source ALREADY written into build_dir (a program with a
    __N__ placeholder substituted), so the copy step does not overwrite it."""
    kqx_name = f"{name}.kqx"
    r = subprocess.run(["kqc", f"{name}.kq", "--kqx", kqx_name],
                       capture_output=True, text=True, cwd=str(build_dir))
    if r.returncode != 0:
        die(f"kqc failed for {name}:\n{r.stdout}\n{r.stderr}")
    for cand in (build_dir / kqx_name, build_dir / "output" / kqx_name):
        if cand.exists():
            return cand
    die(f"kqc reported success for {name} but produced no .kqx")


def build_kqx(name: str, build_dir: Path) -> Path:
    """Compiles programs/{name}.kq via kqc, or assembles+links
    programs/{name}.kqa via kqa/kql -- whichever source exists."""
    kq_src = PROGRAMS_DIR / f"{name}.kq"
    kqa_src = PROGRAMS_DIR / f"{name}.kqa"

    if kq_src.exists():
        # kqc resolves its own source/cache/module paths relative to the
        # invocation's cwd, and gets confused by an absolute input path
        # pointing outside it (confirmed empirically: an out-of-tree
        # absolute path produced a bogus lexer error, not a real one in
        # the source) -- copy the source in and invoke with a bare
        # relative filename, matching how it's invoked everywhere else
        # in this toolchain (kqa/kql too).
        local_src = build_dir / f"{name}.kq"
        shutil.copyfile(kq_src, local_src)
        kqx_name = f"{name}.kqx"
        r = subprocess.run(
            ["kqc", kqx_name.replace(".kqx", ".kq"), "--kqx", kqx_name],
            capture_output=True, text=True, cwd=str(build_dir),
        )
        if r.returncode != 0:
            die(f"kqc failed for {name}:\n{r.stdout}\n{r.stderr}")
        # kqc nests its output under an `output/` subdirectory of the
        # invocation's cwd, even with a plain relative --kqx name
        # (confirmed empirically, not documented).
        kqx = build_dir / kqx_name
        nested = build_dir / "output" / kqx_name
        if nested.exists():
            return nested
        if kqx.exists():
            return kqx
        die(f"kqc reported success for {name} but produced no .kqx at {kqx} or {nested}")

    obj = build_dir / f"{name}.kqo"
    kqx = build_dir / f"{name}.kqx"
    r1 = subprocess.run(["kqa", str(kqa_src), "-o", str(obj)], capture_output=True, text=True)
    if r1.returncode != 0:
        die(f"kqa failed for {name}:\n{r1.stdout}\n{r1.stderr}")
    r2 = subprocess.run(["kql", str(obj), "-o", str(kqx)], capture_output=True, text=True)
    if r2.returncode != 0:
        die(f"kql failed for {name}:\n{r2.stdout}\n{r2.stderr}")
    return kqx


def timed_runs(cmd, runs: int):
    """Returns (times, exit_code, last_stdout) -- exit_code is the LAST
    run's, all runs are asserted to agree with it before returning;
    last_stdout is that same last run's own captured stdout, decoded
    (used by bench_gc to report its own VM-measured gc_time_total
    directly rather than only the wall-clock proxy every other
    benchmark relies on)."""
    times = []
    exit_code = None
    last_stdout = ""
    for _ in range(runs):
        start = time.perf_counter()
        result = subprocess.run(cmd, capture_output=True)
        elapsed = time.perf_counter() - start
        times.append(elapsed)
        last_stdout = result.stdout.decode("utf-8", errors="replace")
        if exit_code is None:
            exit_code = result.returncode
        elif result.returncode != exit_code:
            die(f"non-deterministic exit code from {cmd!r}: {exit_code} then {result.returncode}")
    return times, exit_code, last_stdout


def fmt(seconds: float) -> str:
    if seconds < 1.0:
        return f"{seconds * 1000:.1f}ms"
    return f"{seconds:.3f}s"


def fmt_latency(seconds: float) -> str:
    """Same idea as fmt(), but with a microsecond tier too -- a per-
    message latency divided down from a whole-program time is
    routinely sub-millisecond (fmt()'s own 1-decimal-ms rounds a real
    ~30us value down to a misleading "0.0ms")."""
    if seconds < 0.001:
        return f"{seconds * 1_000_000:.1f}us"
    if seconds < 1.0:
        return f"{seconds * 1000:.3f}ms"
    return f"{seconds:.3f}s"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--c99-cflags", default="-O2 -flto")
    parser.add_argument("--keep-build", action="store_true")
    parser.add_argument(
        "--kqvm", metavar="PATH",
        help="measure this already-built C99 kqvm instead of building one with make and cc "
             "(--c99-cflags is then ignored); required under Windows",
    )
    parser.add_argument(
        "--allow-loaded", action="store_true",
        help="run even when the machine is busy. The ratios may still hold; the "
             "absolute milliseconds will not, so do not quote them.",
    )
    parser.add_argument(
        "--compare-python", action="store_true",
        help="also run the paired Koloq-vs-native-CPython programs (programs/compare/) "
             "and report the kqvm/python ratio per language element",
    )
    args = parser.parse_args()

    check_machine_is_idle(args.allow_loaded, "before")
    check_toolchain()

    # Under Windows "/tmp" is no system directory (it would be C:\tmp).
    build_dir = (Path(tempfile.gettempdir()) if os.name == "nt" else Path("/tmp")) / "kqvm_bench_build"
    build_dir.mkdir(parents=True, exist_ok=True)

    if args.kqvm:
        c99_bin = Path(args.kqvm).resolve()
        if not c99_bin.is_file():
            die(f"--kqvm {args.kqvm}: no such file")
        print(f"Measuring the C99 kqvm {c99_bin} (not rebuilt)")
    elif os.name == "nt":
        die("under Windows, pass --kqvm vm/build/win/kqvm.exe: the C99 VM is built "
            "with CMake + MSVC (vm/build/build_windows.sh), not with make + cc")
    else:
        print(f"Building C99 kqvm ({args.c99_cflags})...")
        c99_bin = build_c99_binary(build_dir, args.c99_cflags)
    # The reference VM, by its path: under Windows the C VM's own kqvm.exe can be on
    # PATH too, and a C VM measured against itself would read as a 1x speedup.
    ref_kqvm = shutil.which("kqvm")
    if os.path.realpath(ref_kqvm) == os.path.realpath(c99_bin):
        die(f"the 'kqvm' on PATH is the C99 VM itself ({ref_kqvm}), not a second VM to compare with")
    print(f"Reference VM: {ref_kqvm}")

    rows = []
    gc_stdout = {}
    for name, extra_args in BENCHMARKS.items():
        print(f"Building {name}...")
        kqx = build_kqx(name, build_dir)

        py_times, py_exit, py_stdout = timed_runs([ref_kqvm] + extra_args + [str(kqx)], args.runs)
        c99_times, c99_exit, c99_stdout = timed_runs([str(c99_bin)] + extra_args + [str(kqx)], args.runs)

        if py_exit != c99_exit:
            die(
                f"{name}: exit code mismatch -- Python VM={py_exit}, C99 VM={c99_exit}. "
                "This is a correctness regression, not a speed measurement."
            )

        py_min, py_med = min(py_times), statistics.median(py_times)
        c99_min, c99_med = min(c99_times), statistics.median(c99_times)
        rows.append((name, py_min, py_med, c99_min, c99_med, py_exit))
        if name == "bench_gc":
            gc_stdout["py"] = py_stdout
            gc_stdout["c99"] = c99_stdout

    cmp_rows = []
    if args.compare_python:
        cmp_runs = min(args.runs, 3)
        for element, n in COMPARE.items():
            print(f"Building compare/{element} (N={n})...")
            kqx = build_compare_kqx(element, n, build_dir)
            kq_times, kq_exit, kq_out = timed_runs([str(c99_bin), "--heap-size", "512M", str(kqx)], cmp_runs)
            py_times, py_exit, py_out = timed_runs(
                [sys.executable, str(COMPARE_DIR / f"cmp_{element}.py"), str(n)], cmp_runs
            )
            if kq_exit != 0 or py_exit != 0:
                die(f"compare/{element}: exit codes kqvm={kq_exit} python={py_exit}")
            if os.name == "nt":
                # CPython's text-mode stdout writes CRLF under Windows; kqvm writes LF.
                py_out = py_out.replace("\r\n", "\n")
            if kq_out != py_out:
                die(f"compare/{element}: OUTPUT DIFFERS between kqvm and python -- a correctness bug, not a speed number:\n"
                    f"kqvm: {kq_out[:200]!r}\npython: {py_out[:200]!r}")
            cmp_rows.append((element, n, min(kq_times), min(py_times)))

    # Before the cleanup: build_dir holds the benchmark binary itself, so
    # anything that still needs to RUN has to run here, not in the report
    # section below. bench_gc's own stdout is captured the same way.
    compaction_out = {}
    for prog, n in (("bench_compact_pause", COMPACT_PAUSE_ITEMS), ("bench_frag_actor", None)):
        src = PROGRAMS_DIR / f"{prog}.kq"
        if not src.exists():
            compaction_out[prog] = "missing"
            continue
        # BaseException, not Exception: build_kqx reports a compile failure by
        # calling die(), which raises SystemExit -- an `except Exception` here
        # let a failed build kill the whole report silently, which is what it
        # did the first time.
        try:
            if n is not None:
                # like the compare/ programs, this one carries a __N__ placeholder
                (build_dir / f"{prog}.kq").write_text(src.read_text().replace("__N__", str(n)))
                kqx = build_kqx_from_local(prog, build_dir)
            else:
                kqx = build_kqx(prog, build_dir)
            r = subprocess.run([str(c99_bin), "--heap-size", "512M", str(kqx)],
                               capture_output=True, text=True, timeout=300)
            compaction_out[prog] = (r.stdout.strip() if r.returncode == 0
                                    else f"FAILED (exit {r.returncode}) {r.stderr.strip()[:120]}")
        except BaseException as exc:                  # noqa: BLE001 - reported, not raised
            compaction_out[prog] = f"FAILED ({type(exc).__name__}: {exc})"

    if not args.keep_build:
        shutil.rmtree(build_dir, ignore_errors=True)

    # Checked AGAIN, before anything is printed: a job that started halfway
    # through is invisible to the up-front check, and a table that has already
    # been printed gets quoted. Nothing polluted reaches stdout.
    check_machine_is_idle(args.allow_loaded, "after the measurements")

    if cmp_rows:
        print()
        print("Koloq (C99 kqvm) vs native CPython, same program logic -- performance track yardstick (target: ratio < 1.0):")
        print(f"{'element':<10} {'N':>10} {'kqvm min':>10} {'python min':>12} {'ratio kqvm/py':>14}")
        print("-" * 60)
        for element, n, kq_min, py_min in cmp_rows:
            ratio = kq_min / py_min if py_min > 0 else float("inf")
            print(f"{element:<10} {n:>10} {fmt(kq_min):>10} {fmt(py_min):>12} {ratio:>13.1f}x")
        print(f"(CPython {sys.version.split()[0]}; each timing is the best of {min(args.runs, 3)} runs)")

    print()
    print(f"{'benchmark':<14} {'py min':>10} {'py med':>10} {'c99 min':>10} {'c99 med':>10} {'speedup (min)':>14} {'exit':>6}")
    print("-" * 80)
    for name, py_min, py_med, c99_min, c99_med, exit_code in rows:
        speedup = py_min / c99_min if c99_min > 0 else float("inf")
        print(
            f"{name:<14} {fmt(py_min):>10} {fmt(py_med):>10} {fmt(c99_min):>10} "
            f"{fmt(c99_med):>10} {speedup:>13.1f}x {exit_code:>6}"
        )
    print()
    built = f"the given {c99_bin.name}, not rebuilt" if args.kqvm else f"built with {args.c99_cflags}"
    print(f"(C99 {built}; each timing is {args.runs} runs; "
          "'min' is the fairest single-shot number, 'med' shows run-to-run noise.)")

    # bench_actor_ping's own row above is a WHOLE-PROGRAM number (3000
    # round trips); divide by that count for the actual per-message
    # latency.
    actor_row = next((r for r in rows if r[0] == "bench_actor_ping"), None)
    if actor_row is not None:
        _, py_min, _, c99_min, _, _ = actor_row
        n = ACTOR_PING_COUNT
        print()
        print(f"Actor message round-trip latency ({n} synchronous send-schedule-dispatch-reply calls):")
        print(f"  Python VM: {fmt_latency(py_min / n)}/msg   C99 VM: {fmt_latency(c99_min / n)}/msg")

    # bench_gc's own row above is wall-clock throughput under sustained
    # allocation pressure; the VM's own gc_time_total (printed by the
    # program itself, read back here) is the actual measured PAUSE time,
    # not a wall-clock proxy.
    if gc_stdout:
        print()
        print("GC pause time (lang.gc.stats().gc_time_total, VM-measured, not wall-clock):")
        for label, key in (("Python VM", "py"), ("C99 VM", "c99")):
            m = re.search(r"^gc_time_total=(\S+)$", gc_stdout.get(key, ""), re.MULTILINE)
            if m:
                print(f"  {label}: {float(m.group(1)) * 1000:.2f}ms total")

    # The compaction programs report the GC pause with and without
    # compaction, so they run here with the rest, on the C VM only: neither
    # has a reference counterpart (the Python VM's collector does not slide).
    print()
    print("Compaction (C99 VM only -- the reference collector does not compact):")
    for prog, what in (("bench_compact_pause", "pause: full collection vs compaction of the same heap"),
                       ("bench_frag_actor", "fragmentation: a long-running actor with churn")):
        print(f"  {what}")
        for line in compaction_out.get(prog, "not run").splitlines():
            print(f"    {line}")

if __name__ == "__main__":
    main()
