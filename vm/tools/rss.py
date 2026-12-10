#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""RAM footprint (peak RSS) of the C99 VM on POSIX/macOS.

Companion to tools/footprint.py, which measures FLASH (per-module code and
rodata). This one measures RAM, and answers the three questions an MCU port
actually asks:

  1. What does the VM cost before the program does anything?  (the floor)
  2. What does a given program add on top of that floor?
  3. Does `--heap-size` cost resident memory, or only address space?

Method. `/usr/bin/time -l` reports "maximum resident set size" in BYTES on
macOS (on Linux the same field is reported in kilobytes by `time -v`, hence the
platform guard below -- rss_linux.py and rss_windows.py sample their own
platforms). Peak RSS, not a sample, because a GC'd runtime's interesting
number is the high-water mark, not wherever it happens to sit at exit.

TRAP, and the reason every run below is exit-code-checked. `kqvm` prints its
usage message and exits 1 on an unrecognised option -- a path that allocates no
heap at all and reports ~2.0 MB peak RSS. A failed run therefore looks like an
EXCELLENT result: unchecked, a measurement gives a clean, reproducible,
entirely fictional table showing that a bigger heap lowers RSS when the
big-heap runs all fail to parse (zsh does not word-split an unquoted
variable, so `--heap-size 16M` arrives as ONE argv entry). Grading a
run without reading its exit code is the same class of mistake as grading a
sweep by its verdict instead of its count. Do not remove these checks.

Usage (from anywhere; paths resolve relative to this file):
    # with the Koloq environment active (KOLOQ_STD_BIN on PATH)
    python3 vm/tools/rss.py
"""
import argparse
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
C99_DIR = TOOLS_DIR.parent
BENCH_DIR = C99_DIR / "bench"
REPO_ROOT = C99_DIR.parent.parent

# One source of truth for the corpus and its sizes: run_bench.py already owns
# them. Duplicating the N values here is exactly how this repo's benchmark
# file list went stale once already (see run_bench.load_makefile_sources...).
sys.path.insert(0, str(BENCH_DIR))
import run_bench  # noqa: E402

MAXRSS_RE = re.compile(r"^\s*(\d+)\s+maximum resident set size", re.M)
FOOTPRINT_RE = re.compile(r"^\s*(\d+)\s+peak memory footprint", re.M)


def die(msg):
    print(f"\nERROR: {msg}", file=sys.stderr)
    sys.exit(1)


def peak_rss(cmd, expect_exit=0, runs=3):
    """Returns (max_rss_bytes, peak_footprint_bytes, stdout) for `cmd`.

    Both numbers are the max over `runs` repetitions. `expect_exit` is
    enforced: see the TRAP note in this file's docstring -- an unchecked
    failing run reports the usage path's tiny RSS and reads as a great result.
    """
    rss_values, fp_values, out = [], [], ""
    for _ in range(runs):
        r = subprocess.run(["/usr/bin/time", "-l"] + [str(c) for c in cmd],
                           capture_output=True, text=True)
        # /usr/bin/time exits with the child's status, and writes its own
        # report to stderr alongside whatever the child wrote there.
        if r.returncode != expect_exit:
            die(f"{' '.join(str(c) for c in cmd)}\n  exited {r.returncode}, expected "
                f"{expect_exit}. NOT a measurement -- refusing to report a number for a "
                f"run that did not do the work.\n  stderr: {r.stderr[-600:]}")
        m = MAXRSS_RE.search(r.stderr)
        if not m:
            die(f"could not find 'maximum resident set size' in /usr/bin/time output for "
                f"{' '.join(str(c) for c in cmd)}:\n{r.stderr[-600:]}")
        rss_values.append(int(m.group(1)))
        f = FOOTPRINT_RE.search(r.stderr)
        if f:
            fp_values.append(int(f.group(1)))
        out = r.stdout
    return max(rss_values), (max(fp_values) if fp_values else 0), out


def mb(n):
    return f"{n / (1024 * 1024):.2f}"


def text_segment_size(binary):
    """__TEXT is file-backed and counted resident once touched; it is the
    floor's largest single component, so the report states it explicitly
    rather than leaving the floor an unexplained constant."""
    r = subprocess.run(["size", "-m", str(binary)], capture_output=True, text=True)
    for line in r.stdout.splitlines():
        m = re.match(r"Segment __TEXT: (\d+)", line.strip())
        if m:
            return int(m.group(1))
    return 0


# What the report needs from the platform: how to measure a run, how big the
# code segment is, and what to CALL each number. This file is the macOS sampler;
# rss_windows.py brings Windows', rss_linux.py Linux's.
# One report, two samplers, so the two tables keep the same rows and columns --
# and a column whose definition differs says so in its own label.
MACOS = {
    "peak": peak_rss,               # (cmd, expect_exit=0, runs=3) -> (rss, fp, stdout)
    "text_size": text_segment_size,
    "rss": "peak RSS",              # maximum resident set size
    "fp": "peak footprint",         # phys_footprint
    "text": "__TEXT",
    "kqvm": C99_DIR / "bin" / "kqvm",
    "notes": [],
}


def main(sampler=None):
    if sampler is None:
        if platform.system() != "Darwin":
            die("this script parses macOS `/usr/bin/time -l` byte-valued maxrss. "
                "On Windows use tools/rss_windows.py, on Linux tools/rss_linux.py; do not "
                "trust a silent port of this one.")
        sampler = MACOS
    peak = sampler["peak"]
    R, F, T = sampler["rss"], sampler["fp"], sampler["text"]

    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--kqvm", default=str(sampler["kqvm"]),
                    help="the C99 binary to measure (default: %s)" % sampler["kqvm"])
    ap.add_argument("--keep-build", action="store_true")
    args = ap.parse_args()

    for note in sampler["notes"]:
        print(note)

    kqvm = Path(args.kqvm)
    if not kqvm.exists():
        die(f"{kqvm} not found -- run `make` in vm first")
    if shutil.which("kqc") is None:
        die("kqc not on PATH -- source the venv and koloq.source first (see docstring)")

    build_dir = Path(tempfile.mkdtemp(prefix="kqvm_rss_"))
    print(f"build dir: {build_dir}")

    text_sz = sampler["text_size"](kqvm)
    print(f"\n{kqvm}: {T} segment = {text_sz} bytes ({mb(text_sz)} MB)")

    # ---- 1. The floor: a program whose main() does nothing at all. --------
    floor_src = build_dir / "rss_floor.kq"
    floor_src.write_text("program rss_floor\n\nfn main() {\n}\n")
    floor_kqx = run_bench.build_kqx_from_local("rss_floor", build_dir)
    floor_rss, floor_fp, _ = peak([kqvm, floor_kqx], runs=args.runs)

    print("\n=== 1. VM floor (empty main) ===")
    print(f"  {R:<15} {floor_rss:>12} B  ({mb(floor_rss)} MB)")
    print(f"  {F:<15} {floor_fp:>12} B  ({mb(floor_fp)} MB)")
    print(f"  {'of which ' + T:<15} {text_sz:>12} B  ({mb(text_sz)} MB, "
          f"{100.0 * text_sz / floor_rss:.0f}% of the floor)")

    # ---- 2. Does --heap-size cost RESIDENT memory, or only address space? -
    print("\n=== 2. --heap-size: reserved vs resident (same empty program) ===")
    print(f"  {'heap':>8}  {R:>12}  {'MB':>7}")
    heap_rows = []
    for hs in ("1M", "16M", "64M", "256M", "512M", "1G"):
        rss, _, _ = peak([kqvm, "--heap-size", hs, floor_kqx], runs=args.runs)
        heap_rows.append((hs, rss))
        print(f"  {hs:>8}  {rss:>12}  {mb(rss):>7}")

    # ---- 3. Per-program RAM cost over the floor. -------------------------
    print("\n=== 3. Per-program peak RSS (over the floor) ===")
    print(f"  {'program':<22} {'N':>10}  {R:>12} {'MB':>7}  {'over floor':>11}")
    prog_rows = []
    for element, n in run_bench.COMPARE.items():
        kqx = run_bench.build_compare_kqx(element, n, build_dir)
        rss, fp, _ = peak([kqvm, "--heap-size", "512M", kqx], runs=args.runs)
        prog_rows.append((f"cmp_{element}", n, rss, rss - floor_rss))
        print(f"  {'cmp_' + element:<22} {n:>10}  {rss:>12} {mb(rss):>7}  "
              f"{mb(rss - floor_rss):>10} MB")

    for name, extra in run_bench.BENCHMARKS.items():
        kqx = run_bench.build_kqx(name, build_dir)
        # These programs do NOT all exit 0: bench_calls ends `halt R3` with
        # R3 = counter mod 256 = 224, its own self-check. Hardcoding 0 here
        # would reject a correct run; hardcoding 224 would accept a broken
        # one. The reference VM decides what the right status is, exactly as
        # run_bench.py cross-checks it -- the guard stays a guard.
        ref = subprocess.run(["kqvm"] + extra + [str(kqx)], capture_output=True)
        rss, fp, _ = peak([kqvm] + extra + [kqx], expect_exit=ref.returncode,
                              runs=args.runs)
        prog_rows.append((name, None, rss, rss - floor_rss))
        print(f"  {name:<22} {'-':>10}  {rss:>12} {mb(rss):>7}  "
              f"{mb(rss - floor_rss):>10} MB")

    # ---- 4. Cost per actor. ---------------------------------------------
    # The C VM gives every actor its OWN private heap -- so "how much RAM
    # does an actor cost" is a question this implementation has to answer,
    # and a microcontroller port has to budget for it on a part with 264 KB
    # of RAM total.
    print("\n=== 4. Cost per spawned actor (C99 VM's per-actor private heap) ===")
    print(f"  {'actors':>8}  {R:>12}  {'MB':>7}  {'per actor':>12}")
    actor_rows = []
    for n in (1, 10, 50, 200):
        src = build_dir / f"rss_actors_{n}.kq"
        src.write_text(
            "program rss_actors\n\n"
            "actor class Idle extends Actor {\n"
            "    fn ping(n: int32) -> int32 {\n"
            "        return n + 1\n"
            "    }\n"
            "}\n\n"
            "fn main() {\n"
            "    var kept : array<Idle, 0> = []\n"
            "    var i: int32 = 0\n"
            f"    while i < {n} {{\n"
            "        var a = spawn<Idle>()\n"
            "        var r => a.ping(i)\n"
            "        kept.push(a)\n"
            "        i = i + 1\n"
            "    }\n"
            "}\n"
        )
        kqx = run_bench.build_kqx_from_local(f"rss_actors_{n}", build_dir)
        rss, _, _ = peak([kqvm, "--heap-size", "256M", kqx], runs=args.runs)
        actor_rows.append((n, rss))
        per = (rss - actor_rows[0][1]) / (n - 1) if n > 1 else 0
        print(f"  {n:>8}  {rss:>12}  {mb(rss):>7}  "
              f"{(str(int(per)) + ' B') if n > 1 else '-':>12}")

    # ---- 5. Real programs: the C VM against its Python twin. -------------
    # NOT "the same .kqx on both VMs" here: the Python VM is 276-376x
    # slower, so cmp_loop at N=5,000,000 alone runs for minutes, and the
    # whole sweep does not finish. RAM, unlike speed, has a cheaper and more honest
    # yardstick anyway -- `kqdis`, the one real program in this corpus, exists
    # twice: compiled Koloq run on the C VM, and the Python disassembler
    # run on CPython. Same input, same output, byte for byte (asserted
    # below), so the two peak-RSS figures are directly comparable.
    print("\n=== 5. Real program: kqdis disassembling itself ===")
    kqdis_kqx = Path.home() / "Dev" / "devenv" / "koloq" / "bin" / "kqx" / "kqdis.kqx"
    if not kqdis_kqx.exists():
        print(f"  SKIPPED: {kqdis_kqx} not found -- run build/build_tools.sh")
    else:
        nat_out = build_dir / "kqdis_native.kqa"
        py_out = build_dir / "kqdis_python.kqa"
        nat_rss, _, _ = peak([kqvm, "--heap-size", "512M", kqdis_kqx, kqdis_kqx,
                                  "-o", nat_out], runs=args.runs)
        py_kqdis = sampler.get("py_kqdis", ["kqdis"])  # Windows: not pip's kqdis.exe launcher
        py_rss, _, _ = peak(py_kqdis + [kqdis_kqx, "-o", py_out], runs=args.runs)
        a, b = nat_out.read_bytes(), py_out.read_bytes()
        if a != b:
            die(f"kqdis native and Python outputs DIFFER ({len(a)} vs {len(b)} bytes) -- "
                "the two are not doing the same work, so their RSS is not comparable. "
                "A stale kqdis.kqx does exactly this: rebuild it before reading any "
                "number from this row.")
        print(f"  output {len(a)} bytes, identical on both sides")
        print(f"  {'kqvm (C99, 512M heap)':<26} {nat_rss:>12} B  {mb(nat_rss):>7} MB")
        print(f"  {'kqdis on CPython':<26} {py_rss:>12} B  {mb(py_rss):>7} MB")
        print(f"  {'ratio':<26} {nat_rss / py_rss:>12.2f}x")

    print("\nNOTE: every row above was exit-code-checked. A row is printed only for a "
          "run that completed with the expected status.")

    if not args.keep_build:
        shutil.rmtree(build_dir, ignore_errors=True)
    else:
        print(f"\nbuild kept at {build_dir}")


if __name__ == "__main__":
    main()
