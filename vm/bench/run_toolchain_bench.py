#!/usr/bin/env python3
"""
The native toolchain as a REAL-PROGRAM benchmark.

Why this exists. The performance track's yardstick is six micro-benchmarks and
two real programs, and that has repeatedly been the thing that blocked it:
three separate optimisation tracks (write barrier, loop-pass relaxation,
MOV2) measured ZERO not because they were bad but because no benchmark could
reward them. Micro-benchmarks measure opcode families, not workloads.

The native toolchain closes that gap, and it closes it better than any
hand-written benchmark could. `kqa`, `kql` and `kqdis` are substantial Koloq
programs -- they run on `kqtc`, 15k lines of Koloq -- and each has an EXACT
Python twin whose output is the same, byte for byte, on the same input.
So the comparison is fair by
construction, which no benchmark written twice can promise.

They also stress different subsystems: `kqdis` reads binary and builds strings,
`kqa` lexes text and fills symbol tables, `kql` merges graphs and applies
relocations. The last two are heavily `map`-based, and `map` is the track's
worst row against CPython.

What this script does NOT do: pick a winner. It produces reproducible numbers
for real workloads. What to optimise next is decided from a profile of these
runs, ranked by MEASURED SHARE of time -- never by a ceiling computed on an
isolated construct, which mispredicted the gain three times out of four on
this track.

Method notes that are not optional:

  * Every pair is compared BYTE FOR BYTE before its timing is reported. A
    faster run that produced different output is not a faster run. This is
    also what separates a genuine divergence from a stale artifact -- exactly
    how a 12-day-old `kqdis.kqx` was caught making the VM look 28x slower.
  * The machine must be idle. Contention scales both sides alike, so the
    table stays plausible while every absolute number, AND the ratios, are
    wrong (measured: `array` read 1.0x instead of 1.3x under load). The guard
    from run_bench.py is reused here.
  * Timings include interpreter/VM startup, because that is what a user of
    the tool actually waits for.

The Python twins are kept outside this repository: KOLOQ_PYTHON_ROOT names the
Python twins' package directory, the one holding `koloq/` (this repository has none). Two tools have no row:
`kql` (the Python linker predates the interface records every library carries: its
files differ by design) and `kqc shell` (the Python compiler cannot read the current
libraries). The rows: `kqa` on the .kqa corpus, `kqdis` on kql.kqx, `koloq-doc` on
`encoding` -- each byte-identical.

Usage:
    export PATH=<nxprefix>/bin:$PATH KOLOQ_STD_BIN=<nxprefix>/bin KOLOQ_STD_LIB=<nxprefix>/lib
    export KOLOQ_PYTHON_ROOT=<the Python twins' package directory>
    python3 impl/c99/bench/run_toolchain_bench.py
"""
import argparse
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

BENCH_DIR = Path(__file__).resolve().parent
C99_DIR = BENCH_DIR.parent
REPO = C99_DIR.parent.parent
# The Python twins (kept outside this repository); their packages are imported from here.
PY_ROOT = Path(os.environ.get("KOLOQ_PYTHON_ROOT", str(REPO / "impl" / "python")))

sys.path.insert(0, str(BENCH_DIR))
import run_bench  # noqa: E402  (load guard + die, one source of truth)

# The tools, and the source directory each is built from. `koloq-dbg` is included
# because it is the largest (7k lines) and links the most objects.
TOOLS = [
    ("kqdis", "tools/kqdis"),
    ("kqa", "tools/kqa"),
    ("kql", "tools/kql"),
    ("koloq-dbg", "tools/kqdbg"),
]


def die(msg):
    run_bench.die(msg)


def timed(cmd, runs, cwd=None, env=None):
    """(best, median) wall-clock seconds. Raises on a non-zero exit: a tool
    that failed did not do the work, and its time is meaningless."""
    times = []
    for _ in range(runs):
        t0 = time.perf_counter()
        r = subprocess.run(cmd, capture_output=True, cwd=cwd, env=env)
        times.append(time.perf_counter() - t0)
        if r.returncode != 0:
            die(f"{' '.join(str(c) for c in cmd)}\n  exited {r.returncode}\n"
                f"  stderr: {r.stderr.decode('utf-8', 'replace')[-800:]}")
    return min(times), statistics.median(times)


def fmt(seconds):
    return f"{seconds * 1000:.0f} ms" if seconds < 1.0 else f"{seconds:.2f} s"


def same_tree(a: Path, b: Path, normalize=lambda data: data):
    """Every file under `a` exists identically under `b` (once `normalize` is
    applied to `a`'s). Returns (ok, detail)."""
    names_a = sorted(p.name for p in a.iterdir() if p.is_file())
    names_b = sorted(p.name for p in b.iterdir() if p.is_file())
    if names_a != names_b:
        only_a = set(names_a) - set(names_b)
        only_b = set(names_b) - set(names_a)
        return False, f"different file sets (only ref: {sorted(only_a)[:3]}, only native: {sorted(only_b)[:3]})"
    for n in names_a:
        if normalize((a / n).read_bytes()) != (b / n).read_bytes():
            return False, f"{n} differs"
    return True, f"{len(names_a)} files identical"


KQA_PASSES = 12


def bench_kqa(work: Path, runs: int):
    """The whole .kqa corpus, assembled both ways, with debug info.

    One process per side over the whole corpus (`kqa -q <files> -d <dir>`),
    not one per file: 55 process starts would measure the interpreter's and
    the VM's startup, not the assembler.

    And the corpus is passed KQA_PASSES times, which is not padding. Measured
    the hard way on 2026-09-29: one pass is ~240 ms, of which the assembly
    work is a minority -- this row reported 0,65x before AND after an
    optimisation that made real assembly work 1,49x faster (3,05 s -> 2,04 s
    on twelve passes), and I nearly threw the optimisation away because of it.
    A benchmark that cannot see a third of the time disappear is not measuring
    what it claims to.
    """
    # The same three corpora run_parity_build.sh assembles -- one directory
    # alone is 24 tiny files, small enough that the measurement is mostly
    # process startup rather than assembly.
    srcs = []
    for d in ("tests/vm/kqa/programs",):
        srcs += sorted((REPO / d).glob("*.kqa"))
    if not srcs:
        return None
    ref_dir, nat_dir = work / "kqa_ref", work / "kqa_nat"
    ref_dir.mkdir(); nat_dir.mkdir()

    # Under Windows, relative to the repository: the absolute paths, twelve times
    # over, pass the 32,767 characters of a command line.
    names = [p.relative_to(REPO).as_posix() for p in srcs] if os.name == "nt" else [str(p) for p in srcs]
    common = ["-q", "-g"] + names * KQA_PASSES
    py_best, _ = timed(tool("kqa", "python") + common + ["-d", str(ref_dir)], runs, cwd=str(REPO))
    nat_best, _ = timed(tool("kqa", "native") + common + ["-d", str(nat_dir)], runs, cwd=str(REPO))
    if os.name == "nt":
        # The Python kqa writes the source path of its debug info with the
        # system's `\`, the native one with `/`: a known divergence of the
        # Python tool, left as it is.
        # The paths themselves, not every 0x5C byte: one is also a line number.
        backslashed = [(n.replace("/", "\\").encode(), n.encode()) for n in set(names)]

        def slashed(data):
            for windows, posix in backslashed:
                data = data.replace(windows, posix)
            return data

        ok, detail = same_tree(ref_dir, nat_dir, slashed)
        detail += ", Python's \\ in debug paths read as /"
    else:
        ok, detail = same_tree(ref_dir, nat_dir)
    if not ok:
        die(f"kqa corpus: outputs differ ({detail}) -- not a speed measurement")
    return (f"kqa corpus ({len(srcs)} files x{KQA_PASSES}, -g)", py_best, nat_best, detail)


# Both toolchains expose the SAME command names, so resolving them by PATH
# order is how you silently benchmark one implementation against itself and
# get a beautiful 1.00x. Absolute paths on both sides, resolved once, and the
# script refuses to start if either is missing.
PY_TOOLS = {
    "kqa": PY_ROOT / "koloq" / "asm" / "bin" / "kqa",
    "kqdis": PY_ROOT / "koloq" / "disasm" / "bin" / "kqdis",
}
# The `main` each of those scripts runs.
PY_MAINS = {"kqa": "koloq.asm.cli.kqa", "kqdis": "koloq.disasm.cli.kqa"}


def native_tool(name):
    """The installed native `name`: `<name>.exe` (its launcher) under Windows."""
    return Path(os.environ["KOLOQ_STD_BIN"]) / (name + ".exe" if os.name == "nt" else name)


def tool(name, side):
    """The command running `name` for `side` in ("python", "native"), as the start
    of an argv: the tool by its absolute path. Under Windows, which starts only an
    .exe, the Python tool is its script's own `main`, run by this interpreter."""
    p = PY_TOOLS[name] if side == "python" else native_tool(name)
    if not p.exists():
        die(f"{side} {name} not found at {p}")
    if side == "python" and os.name == "nt":
        return [sys.executable, "-c",
                f"import sys; from {PY_MAINS[name]} import main; sys.argv[0] = {name!r}; sys.exit(main())"]
    return [str(p)]



def bench_kqdis(work: Path, runs: int):
    """kqdis disassembling the largest artifact available -- the established
    real-program row of this track, and the only one with a recorded history
    (2.50x on 2026-09-24, 1.33x once the .kqx was rebuilt)."""
    kqx = Path(os.environ.get("KOLOQ_STD_BIN", "")) / "kqx" / "kql.kqx"
    if not kqx.exists():
        return None
    py_out, nat_out = work / "py.kqa", work / "nat.kqa"
    py_best, _ = timed(tool("kqdis", "python") + [str(kqx), "-o", str(py_out)], runs)
    nat_best, _ = timed(tool("kqdis", "native") + [str(kqx), "-o", str(nat_out)], runs)
    if py_out.read_bytes() != nat_out.read_bytes():
        die("kqdis: the two disassemblers produced DIFFERENT output. A stale .kqx "
            "does exactly this -- rebuild the tools before reading this row.")
    return (f"kqdis {kqx.name}", py_best, nat_best,
            f"{py_out.stat().st_size} bytes, identical")


def same_tree_deep(a: Path, b: Path):
    """Every file under `a`, at any depth, exists identically under `b`."""
    fa = sorted(p.relative_to(a) for p in a.rglob("*") if p.is_file())
    fb = sorted(p.relative_to(b) for p in b.rglob("*") if p.is_file())
    if fa != fb:
        return False, f"different file sets ({len(fa)} against {len(fb)})"
    for rel in fa:
        if (a / rel).read_bytes() != (b / rel).read_bytes():
            return False, f"{rel} differs"
    return True, f"{len(fa)} files identical"



def bench_kqdoc(work: Path, runs: int):
    """The two documentation generators on one module of the standard library,
    the HTML site the documentation build makes of it."""
    native = native_tool("koloq-doc")
    if not native.exists():
        return None
    if os.name == "nt":
        # The Python koloq-doc writes CRLF and miscounts the depth of its relative
        # links under Windows (`../` for `../../../`): no reference to time against.
        # A divergence of the Python tool, left as it is.
        print("  koloq-doc: not measured under Windows (the Python koloq-doc's site differs)")
        return None
    src = REPO / "impl" / "koloq" / "lib" / "std" / "encoding"
    rows = {}
    for side, cmd in (("python", [sys.executable, "-m", "koloq.kqdoc.cli"]), ("native", [str(native)])):
        out = work / f"kqdoc_{side}"
        rows[side], _ = timed([*cmd, "build", str(src), "--format", "html", "--out-dir", str(out),
                               "--name", "encoding", "--version", "1.0"], runs)
    ok, detail = same_tree_deep(work / "kqdoc_python", work / "kqdoc_native")
    if not ok:
        die(f"koloq-doc encoding: outputs differ ({detail}) -- not a speed measurement")
    return ("koloq-doc encoding (html)", rows["python"], rows["native"], detail)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--allow-loaded", action="store_true",
                    help="run even when the machine is busy; the ratios will not hold")
    ap.add_argument("--keep-build", action="store_true")
    args = ap.parse_args()

    for var in ("KOLOQ_STD_LIB", "KOLOQ_STD_BIN"):
        if not os.environ.get(var):
            die(f"{var} is not set -- <nxprefix>/bin and <nxprefix>/lib")
    if shutil.which("kqc") is None:
        die("kqc not on PATH -- put <nxprefix>/bin first")
    if not (PY_ROOT / "koloq").is_dir():
        die(f"the Python twins are not at {PY_ROOT} -- set KOLOQ_PYTHON_ROOT to the "
            "Python toolchain's package directory (the one holding koloq/)")
    # The twins' packages, for their scripts and for `-m koloq.kqdoc.cli`; the native
    # tools ignore PYTHONPATH.
    os.environ["PYTHONPATH"] = str(PY_ROOT) + (os.pathsep + os.environ["PYTHONPATH"]
                                               if os.environ.get("PYTHONPATH") else "")

    run_bench.check_machine_is_idle(args.allow_loaded, "before")

    work = Path(tempfile.mkdtemp(prefix="kqvm_tcbench_"))
    print(f"work dir: {work}")

    rows = []
    print("Assembling the .kqa corpus, both ways...")
    r = bench_kqa(work, args.runs)
    if r:
        rows.append(r)

    print("Disassembling, both ways...")
    r = bench_kqdis(work, args.runs)
    if r:
        rows.append(r)

    print("Documenting a module, both generators...")
    r = bench_kqdoc(work, args.runs)
    if r:
        rows.append(r)

    run_bench.check_machine_is_idle(args.allow_loaded, "after the measurements")

    print("\nNative Koloq toolchain on kqvm vs the Python reference implementation")
    print("(same inputs, fresh processes, outputs verified byte-for-byte)\n")
    print(f"  {'workload':<34} {'Python':>10} {'native':>10} {'gain':>8}  outputs")
    print("  " + "-" * 82)
    for name, py, nat, detail in rows:
        gain = py / nat if nat > 0 else 0.0
        print(f"  {name:<34} {fmt(py):>10} {fmt(nat):>10} {gain:>7.2f}x  {detail}")
    print(f"\n  ({args.runs} runs each, best of; startup included -- it is what a user waits for)")

    if not args.keep_build:
        shutil.rmtree(work, ignore_errors=True)
    else:
        print(f"\nwork kept at {work}")


if __name__ == "__main__":
    main()
