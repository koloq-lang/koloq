#!/usr/bin/env python3
"""
Where the time actually goes on REAL programs.

This is a TIME profile, deliberately, and not the opcode profile the VM can
already produce (KQVM_ENABLE_OPCODE_PROFILE). Instruction counts do not predict
time on this VM, verified three separate times: MOV2 was withdrawn because it
removed instructions AND cost time; relaxing the loop pass removed 15 % of
executed instructions for 0 % of time; the register return convention won
17.7 % at constant instruction count. So the only admissible input to "what do
we optimise next" is a measured SHARE of wall-clock time.

Method: macOS `sample` at 1 ms on the running VM, leaf-of-stack attribution,
aggregated into subsystems. Threads parked in the scheduler
(`__psynch_cvwait`) are excluded -- an idle worker is not work, and it is the
bulk of the raw samples.

The workloads are the two rows the toolchain benchmark says the VM LOSES on
(`run_toolchain_bench.py`): `kqdis` disassembling, and `kqa` assembling. Both
are text-shaped, while the five link rows the VM wins are binary-structure
shaped -- the hypothesis this script exists to confirm or kill.

Usage:
    # with the Koloq environment active (KOLOQ_STD_BIN on PATH)
    python3 vm/bench/profile_real.py
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_bench  # noqa: E402  (the load guard, one source of truth)

BENCH_DIR = Path(__file__).resolve().parent
C99_DIR = BENCH_DIR.parent
REPO = C99_DIR.parent.parent
KQVM = C99_DIR / "bin" / "kqvm"

# Subsystem for a VM symbol. Ordered: the FIRST pattern that matches wins, so
# the specific ones come before the general ones. Every bucket name is a thing
# one could actually go and optimise; "other" is deliberately kept visible
# rather than folded away, because a large "other" means this map is wrong.
BUCKETS = [
    ("string/utf8",  r"^kqvm_(cpu_)?(utf8|str_|string)"),
    ("map",          r"^kqvm_(map|root_map)"),
    ("array",        r"^kqvm_array"),
    ("GC",           r"^kqvm_gc"),
    ("heap/alloc",   r"^kqvm_heap"),
    ("RTTI resolve", r"^kqvm_(rtti|resolve_)"),
    ("value codec",  r"^kqvm_(val_|slot_)"),
    ("dispatch",     r"^kqvm_cpu_run$"),
    ("call/frame",   r"^kqvm_(cpu_stack|cpu_call|unwind|cpu_frame)"),
    ("compare/cast", r"^kqvm_(compare|cast|jcmp)"),
    ("natives",      r"^kqvm_native"),
    ("VM other",     r"^kqvm_"),
    ("libc/platform", r"^_?(platform_|memcpy|memmove|memset|malloc|free|szone)"),
]

# Threads that are not doing the program's work. Excluding them is not
# cosmetic: they are ~90 % of the raw samples and would drown every real row.
# `read` is in this list for a specific, verified reason: it is the SIGNAL
# MANAGER thread parked on its self-pipe (kqvm_signal_manager_run -> read),
# confirmed in the call graph, not the program reading its input. Every worker
# of the actor scheduler sits in __psynch_cvwait the same way.
IDLE = re.compile(r"__psynch_cvwait|__workq_kernreturn|kevent|semaphore_wait|"
                  r"mach_msg2?_trap|^read$|^poll$|^select$|^__select$")

# `sample` samples every thread at the same rate, so the main thread's own
# total is the exact denominator. The filter above is checked against it: if
# the two disagree, the filter is dropping real work or keeping idle time, and
# the profile is not to be read.
MAIN_THREAD = re.compile(r"^\s*(\d+)\s+Thread_\S+\s+DispatchQueue_1: com\.apple\.main-thread", re.M)

LEAF = re.compile(r"^\s+(\S+)\s+\(in ([^)]+)\)\s+(\d+)\s*$")


def die(msg):
    print(f"\nERROR: {msg}", file=sys.stderr)
    sys.exit(1)


def bucket_of(sym):
    for name, pat in BUCKETS:
        if re.match(pat, sym):
            return name
    return "other"


def parse_sample(path):
    """Leaf-of-stack counts from a `sample` report, minus the idle threads."""
    text = Path(path).read_text(errors="replace")
    m = re.search(r"Sort by top of stack.*?\n(.*?)(\n\n|\Z)", text, re.S)
    if not m:
        die(f"no leaf section in {path} -- did `sample` attach in time?")
    counts = Counter()
    for line in m.group(1).splitlines():
        mm = LEAF.match(line)
        if not mm:
            continue
        sym, lib, n = mm.group(1), mm.group(2), int(mm.group(3))
        if IDLE.search(sym):
            continue
        counts[(sym, lib)] += n

    mt = MAIN_THREAD.search(text)
    main_total = int(mt.group(1)) if mt else None
    kept = sum(counts.values())
    if main_total:
        # `sample` collapses leaves seen fewer than 5 times, so `kept` is
        # slightly UNDER the main thread's total; a large gap the other way, or
        # a big shortfall, means the idle filter is wrong.
        # A worker thread that briefly does real work IS work, so `kept` may
        # legitimately exceed the main thread's own total by a little. What
        # must not happen is idle time LEAKING IN (a large excess) or real
        # work being filtered OUT (a shortfall) -- either makes every share
        # below wrong, so those stay fatal.
        if kept > main_total * 2.0 or kept < main_total * 0.80:
            die(f"{path}: kept {kept} samples but the main thread has {main_total}. "
                "The idle-thread filter is wrong, so the shares below would be too.")
        if kept > main_total * 1.10:
            print(f"  (note: {kept} samples kept vs {main_total} on the main thread -- "
                  "worker threads contributed real work)")
    return counts, main_total


def profile(label, argv, seconds, out_dir, optional=False):
    """Runs argv under `sample`, returns (buckets, symbols, total, main_total),
    or None when `optional` and the run could not be profiled."""
    rep = out_dir / f"{label}.sample"
    proc = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    s = subprocess.run(["sample", str(proc.pid), str(seconds), "1", "-f", str(rep)],
                       capture_output=True)
    rc = proc.wait()
    if rc != 0 or s.returncode != 0 or not rep.exists():
        why = (f"exited {rc}" if rc != 0 else
               f"sample failed: {s.stderr.decode('utf-8', 'replace')[-200:]}")
        if optional:
            print(f"  ({label}: not profiled -- {why})")
            return None
        die(f"{label}: {why} -- a profile of a run that did not do the work "
            "is worthless")
    syms, main_total = parse_sample(rep)
    buckets = Counter()
    for (sym, _lib), n in syms.items():
        buckets[bucket_of(sym)] += n
    return buckets, syms, sum(syms.values()), main_total


def report(label, buckets, syms, total, main_total):
    print(f"\n=== {label} — {total} main-thread samples out of {main_total} "
          f"(1 ms; idle threads — workers and the signal handler — excluded) ===")
    if total < 300:
        print("  WARNING: fewer than 300 samples, too coarse to rank.")
    print(f"  {'subsystem':<16} {'share':>7}  {'samples':>7}")
    for name, n in buckets.most_common():
        print(f"  {name:<16} {100.0 * n / total:>6.1f}% {n:>8}")
    print(f"\n  10 most expensive symbols:")
    for (sym, lib), n in syms.most_common(10):
        print(f"    {100.0 * n / total:>5.1f}%  {sym}  ({lib})")


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seconds", type=int, default=12,
                    help="sampling window; must outlast the workload")
    ap.add_argument("--repeat", type=int, default=12,
                    help="how many times the kqa corpus is passed, to make the run "
                         "long enough to sample (one pass is ~240 ms = ~240 samples)")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--allow-loaded", action="store_true",
                    help="profile anyway on a busy machine; the SHARES stay usable, the "
                         "sample COUNTS cannot be compared with another run")
    args = ap.parse_args()

    std_bin = os.environ.get("KOLOQ_STD_BIN")
    if not std_bin:
        die("KOLOQ_STD_BIN is not set -- source the venv and koloq.source first")
    if not KQVM.exists():
        die(f"{KQVM} not found -- run `make` in vm first")

    # Shares survive contention better than absolute times do, but the sample
    # COUNT is wall-clock time in milliseconds -- and comparing counts between
    # a before and an after run is exactly how this profile gets used. A run
    # taken at load 3.0 against one taken at 0.3 would invent or hide a gain.
    run_bench.check_machine_is_idle(args.allow_loaded, "before")

    out = Path(tempfile.mkdtemp(prefix="kqvm_prof_"))
    print(f"work dir: {out}")
    kqx = Path(std_bin) / "kqx"

    # --- kqdis: disassembling the largest artifact in the tree ---------------
    b, s, t, mt = profile(
        "kqdis", [str(KQVM), "--heap-size", "512M", str(kqx / "kqdis.kqx"),
                str(kqx / "kql.kqx"), "-o", str(out / "x.kqa")],
        args.seconds, out)
    report("kqdis — disassembling kql.kqx", b, s, t, mt)

    # --- kqa: the corpus, repeated so the run is long enough to sample ----
    srcs = []
    for d in ("tests/vm/kqa/programs",):
        srcs += sorted(str(p) for p in (REPO / d).glob("*.kqa"))
    if not srcs:
        die("no .kqa corpus found")
    (out / "kqa_out").mkdir()
    b, s, t, mt = profile(
        "kqa", [str(KQVM), "--heap-size", "512M", str(kqx / "kqa.kqx"),
                "-q", "-g"] + srcs * args.repeat + ["-d", str(out / "kqa_out")],
        args.seconds, out)
    report(f"kqa — assembling {len(srcs)} files x{args.repeat}", b, s, t, mt)

    # --- kql: the row the VM WINS, as a control -------------------------
    # Without it the two losing profiles have nothing to be read against, and
    # "strings are expensive" could just be "everything is expensive".
    # A .kqo assembled from the corpus, linked repeatedly: self-contained (no
    # library resolution to get right) and the same linker path the winning
    # rows exercise.
    ctl_dir = out / "ctl_obj"
    ctl_dir.mkdir()
    r = subprocess.run([str(KQVM), "--heap-size", "512M", str(kqx / "kqa.kqx"),
                        "-q", "-d", str(ctl_dir)] + srcs, capture_output=True)
    if r.returncode != 0:
        die("could not assemble the control objects: "
            + r.stderr.decode("utf-8", "replace")[-400:])
    objs = sorted(ctl_dir.glob("*.kqo"), key=lambda p: p.stat().st_size, reverse=True)
    if not objs:
        die("no control objects were produced")
    # One object, linked as an executable. NOT all of them at once: every
    # corpus program has its own `main`, so a combined link is refused -- and
    # a control that does not run tells us nothing.
    res = profile(
        "kql", [str(KQVM), "--heap-size", "512M", str(kqx / "kql.kqx"),
                "-q", "-o", str(out / "ctl.kqx"), str(objs[0])],
        args.seconds, out, optional=True)
    if res is None:
        print("\n(kql control: not profiled -- see above. The two profiles "
              "above can be read without it, but it would have shown whether "
              "kqvm_cpu_utf8_byte_offset_cached is really absent from a binary workload.)")
    else:
        b, s, t, mt = res
        if t >= 300:
            report("kql — control (a row the VM wins)", b, s, t, mt)
        else:
            print(f"\n(kql control: {t} samples, too short to read — "
                  "linking a single object ends before the sampler attaches)")

    run_bench.check_machine_is_idle(args.allow_loaded, "after the profiles")

    if args.keep:
        print(f"\nsamples kept in {out}")


if __name__ == "__main__":
    main()
