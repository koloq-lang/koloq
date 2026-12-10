#!/usr/bin/env python3
"""
A/B comparison of two C VMs, back to back: is change B faster or slower than A?

Builds `bin/kqvm` from two revisions of the repository (any git revision, or
WORKTREE for the working tree as it is, uncommitted changes included), then
runs the same programs on both, INTERLEAVED -- A, B, then B, A, round after
round -- so that a drift of the machine during the run weighs on both sides
alike. For each program it reports the median wall time, the median CPU cycles
and retired instructions where the platform gives them (macOS
`/usr/bin/time -l`), and the spread of each side, which is the noise any
difference has to stand out of.

What it compares is the VM, not the compiler: every program is compiled ONCE,
by the toolchain of the current environment, and the same `.kqx` runs on both
VMs. A `.kqx` built by today's compiler may not run on a VM much older than
the compiler (R3 changed what the compiler emits, for instance): the run then
fails or its output differs from the other side's, and the script says so
instead of reporting a time. Only a completed run with the same exit status
and the same output on both sides is measured.

This is the tool the R3 measurements were made with, put back in the
repository: it lived in a session's scratch directory and was lost with it.

Usage (environment sourced, as for run_bench.py):

    python3 impl/c99/bench/ab_compare.py da0c39a5 main
    python3 impl/c99/bench/ab_compare.py main WORKTREE --programs cmp_class,bench_gc
    python3 impl/c99/bench/ab_compare.py HEAD~1 HEAD --runs 9 --json /tmp/ab.json

Options:
    --runs N            interleaved rounds (default 7: a median of 7 per side),
                        after one uncounted warm-up run of each side
    --programs a,b,...  among the cmp_* elements and the bench_* programs of
                        run_bench.py, and the real programs real_kqdis, real_kqa,
                        real_kqc, real_kqdoc, real_toml (default: all of them);
                        `micro` and `real` name the two groups
    --allow-loaded      measure on a busy machine anyway (the ratios may hold;
                        the milliseconds do not)
    --env-a DIR, --env-b DIR
                        a development environment (impl/build/devenv.sh) per side:
                        its toolchain compiles that side's programs and gives its
                        native tools, instead of compiling once with the current
                        environment's -- across a change of the ABI identity (a
                        format revision), each VM only loads binaries of its own
    --cache DIR         where the two VMs are built (default $TMPDIR/kqvm-ab);
                        a revision already built is reused, WORKTREE never is
    --json PATH         also write the results as JSON

Rules this tool exists to enforce, each learned by a measurement that misled:
    - measure on an idle machine: a busy one makes timings wrong, not slow,
      and the ratios between programs move too;
    - only a run that completed with the expected output is a measurement;
    - a difference smaller than the spread of either side is not one.
"""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

BENCH_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(BENCH_DIR))
import run_bench  # noqa: E402  (the program table, the builds, the load check)

REPO = BENCH_DIR.parent.parent.parent
WORKTREE = "WORKTREE"

# The set R3 was judged on (step 7), and R4 is to be.
MICRO_PROGRAMS = ["cmp_fib", "cmp_class", "cmp_map", "cmp_array", "cmp_string", "cmp_struct",
                  "bench_fib", "bench_gc"]
# Real programs: the native tools, each a large Koloq program, on fixed inputs.
REAL_PROGRAMS = ["real_kqdis", "real_kqa", "real_kqc", "real_kqdoc", "real_toml"]
DEFAULT_PROGRAMS = MICRO_PROGRAMS + REAL_PROGRAMS


def die(msg):
    print(f"error: {msg}", file=sys.stderr)
    sys.exit(2)


def git(*args):
    r = subprocess.run(["git", "-C", str(REPO), *args], capture_output=True, text=True)
    if r.returncode != 0:
        die(f"git {' '.join(args)}: {r.stderr.strip()}")
    return r.stdout.strip()


def build_vm(rev, cache):
    """bin/kqvm of `rev`, built from that revision's impl/c99 with its own Makefile."""
    if rev == WORKTREE:
        label = "WORKTREE"
        src = cache / "worktree"
        if src.exists():
            shutil.rmtree(src)
        src.mkdir(parents=True)
        subprocess.run(["rsync", "-a", "--exclude", "bin/", "--exclude", "build/obj/",
                        f"{REPO}/impl/c99/", f"{src}/impl/c99/"], check=True)
    else:
        sha = git("rev-parse", "--short=12", rev)
        label = f"{rev} ({sha})" if rev != sha else sha
        src = cache / sha
        vm = src / "impl" / "c99" / "bin" / "kqvm"
        if vm.exists():
            return vm, label
        src.mkdir(parents=True, exist_ok=True)
        archive = subprocess.run(["git", "-C", str(REPO), "archive", sha, "impl/c99"],
                                 capture_output=True, check=True).stdout
        subprocess.run(["tar", "-x", "-C", str(src)], input=archive, check=True)
    jobs = str(os.cpu_count() or 4)
    r = subprocess.run(["make", "-C", str(src / "impl" / "c99"), "-j", jobs, "bin/kqvm"],
                       capture_output=True, text=True)
    vm = src / "impl" / "c99" / "bin" / "kqvm"
    if r.returncode != 0 or not vm.exists():
        die(f"the VM of {label} did not build:\n{r.stdout[-2000:]}\n{r.stderr[-2000:]}")
    return vm, label


class Load:
    """One program to run on both VMs: how to start it in a fresh directory, and
    what of its result must be the same from one run to the next and between
    the two VMs (its stdout, a file it writes, or a directory it fills)."""

    def __init__(self, kqx, vm_args, argv=lambda out: [], cwd=None, result="stdout"):
        self.kqx, self.vm_args, self.argv, self.cwd, self.result = kqx, vm_args, argv, cwd, result

    def command(self, vm, out):
        args = self.argv(out)
        return [str(vm), *self.vm_args, str(self.kqx), *(["--", *args] if args else [])]


def digest(out, result, stdout):
    """The fingerprint of what a run produced."""
    h = hashlib.sha256()
    if result == "stdout":
        h.update(stdout)
    elif result.endswith("/"):
        root = out / result.rstrip("/")
        for p in sorted(root.rglob("*")):
            if p.is_file():
                h.update(str(p.relative_to(root)).encode() + b"\0" + p.read_bytes())
    else:
        h.update((out / result).read_bytes())
    return h.hexdigest()


def tool_kqx(name):
    kqx = Path(os.environ.get("KOLOQ_STD_BIN", "")) / "kqx" / f"{name}.kqx"
    if not kqx.exists():
        die(f"{kqx} not found: the native tools are built by impl/build/build.sh all")
    return kqx


def real_load(name, build_dir):
    """The real programs. Each is a native tool (a .kqx of KOLOQ_STD_BIN, run with
    the heap its launcher gives it, build/build_tools.sh) on an input
    that does not change, or a reader of the standard library on real data."""
    lib = os.environ.get("KOLOQ_STD_LIB", "")
    if name == "real_kqdis":
        # kqdis on kql.kqx: binary read, tables, a large text output (13 MB).
        target = tool_kqx("kql")
        return Load(tool_kqx("kqdis"), ["--heap-size", "512M"],
                    lambda out: [str(target), "-o", str(out / "out.kqa")], result="out.kqa")
    if name == "real_kqa":
        # kqa on the .kqa corpus, twelve passes (one is dominated by start-up:
        # run_toolchain_bench.py, KQA_PASSES): lexing text, symbol tables.
        srcs = []
        for d in ("tests/vm/kqa/programs",):
            srcs += sorted(str(p) for p in (REPO / d).glob("*.kqa"))
        return Load(tool_kqx("kqa"), ["--heap-size", "512M"],
                    lambda out: ["-q", "-g", *(srcs * 12), "-d", str(out / "o")], result="o/")
    if name == "real_kqc":
        # The native compiler on `shell`, a middle-sized library of the standard
        # library: a whole compile, front end to linker, on real source.
        src = REPO / "impl" / "koloq" / "lib" / "std"
        return Load(tool_kqx("kqc"), ["--heap-size", "2G"],
                    lambda out: ["shell", "-f", "-O", "1", "-c", str(out / "cache"), "-d", str(out / "o"),
                                 "-l", lib, "--kqs", "shell.kqs"],
                    cwd=src, result="o/")
    if name == "real_kqdoc":
        # koloq-doc on one module of the standard library: parsing, Markdown, HTML.
        src = REPO / "impl" / "koloq" / "lib" / "std" / "encoding"
        return Load(tool_kqx("koloq-doc"), ["--heap-size", "1G"],
                    lambda out: ["build", str(src), "--format", "html", "--out-dir", str(out / "site"),
                                 "--name", "encoding", "--version", "1.0"], result="site/")
    if name == "real_toml":
        kqx = run_bench.build_kqx("real_toml", build_dir)
        lock = REPO / "doc" / "lang" / "demo" / "koloq.lock"
        return Load(kqx, ["--heap-size", "512M"], lambda out: [str(lock), "20"])
    die(f"unknown program {name!r}")


def use_environment(prefix):
    """Points this process, and the compilers it runs, at the development environment `prefix`."""
    root = Path(prefix)
    for var, sub_dir in (("KOLOQ_STD_BIN", "bin"), ("KOLOQ_STD_LIB", "lib"), ("KOLOQ_STD_DOC", "doc")):
        os.environ[var] = str(root / sub_dir)
    os.environ["PATH"] = str(root / "bin") + os.pathsep + os.environ.get("PATH", "")


def compile_programs(names, build_dir):
    """name -> Load, with the arguments run_bench.py uses for its programs."""
    out = {}
    for name in names:
        if name.startswith("cmp_"):
            element = name[len("cmp_"):]
            if element not in run_bench.COMPARE:
                die(f"unknown element {element!r}; known: {', '.join(sorted(run_bench.COMPARE))}")
            kqx = run_bench.build_compare_kqx(element, run_bench.COMPARE[element], build_dir)
            out[name] = Load(kqx, ["--heap-size", "512M"])
        elif name in run_bench.BENCHMARKS:
            out[name] = Load(run_bench.build_kqx(name, build_dir), list(run_bench.BENCHMARKS[name]))
        elif name.startswith("real_"):
            out[name] = real_load(name, build_dir)
        else:
            die(f"unknown program {name!r}")
    return out


TIME_CMD = ["/usr/bin/time", "-l"] if platform.system() == "Darwin" else ["/usr/bin/time", "-v"]


def parse_time(stderr):
    """(wall seconds, cycles or None, instructions or None) from /usr/bin/time."""
    wall = cycles = instr = None
    for line in stderr.splitlines():
        s = line.strip()
        m = re.match(r"([\d.]+) real", s)
        if m:
            wall = float(m.group(1))
        m = re.match(r"(\d+)\s+cycles elapsed", s)
        if m:
            cycles = int(m.group(1))
        m = re.match(r"(\d+)\s+instructions retired", s)
        if m:
            instr = int(m.group(1))
        m = re.match(r"Elapsed \(wall clock\) time.*: (?:(\d+):)?(\d+):([\d.]+)", s)
        if m:
            h = int(m.group(1) or 0)
            wall = h * 3600 + int(m.group(2)) * 60 + float(m.group(3))
    return wall, cycles, instr


def run_once(vm, load, out):
    # A fresh directory per run: a tool that writes its result must not find
    # the previous run's (kqc's cache, kqa's objects).
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    # The wall time is taken here: /usr/bin/time prints it to 10 ms, which is
    # the whole run of the shorter programs. Its own cost is the same on both
    # sides; the cycles and instructions it reports are the VM's alone.
    start = time.perf_counter()
    r = subprocess.run([*TIME_CMD, *load.command(vm, out)], capture_output=True,
                       stdin=subprocess.DEVNULL, cwd=str(load.cwd) if load.cwd else None)
    wall = time.perf_counter() - start
    err = r.stderr.decode("utf-8", errors="replace")
    _, cycles, instr = parse_time(err)
    try:
        result = digest(out, load.result, r.stdout)
    except OSError as e:
        result = f"no result: {e}"
    return {"exit": r.returncode, "stdout": result, "wall": wall, "cycles": cycles, "instr": instr,
            "stderr": err[-600:]}


def spread(values):
    if len(values) < 2:
        return 0.0
    return (max(values) - min(values)) / statistics.median(values)


def summarize(runs):
    walls = [r["wall"] for r in runs if r["wall"] is not None]
    cyc = [r["cycles"] for r in runs if r["cycles"] is not None]
    ins = [r["instr"] for r in runs if r["instr"] is not None]
    return {
        "wall_median": statistics.median(walls) if walls else None,
        "wall_spread": spread(walls) if walls else None,
        "cycles_median": statistics.median(cyc) if cyc else None,
        "cycles_spread": spread(cyc) if cyc else None,
        "instr_median": statistics.median(ins) if ins else None,
    }


def delta(a, b):
    if a is None or b is None or a == 0:
        return None
    return (b - a) / a


def pct(x):
    return "    n/a" if x is None else f"{x * 100:+6.1f}%"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("a", help="the reference revision (or WORKTREE)")
    ap.add_argument("b", help="the revision compared to it (or WORKTREE)")
    ap.add_argument("--runs", type=int, default=7)
    ap.add_argument("--programs", default=",".join(DEFAULT_PROGRAMS))
    ap.add_argument("--allow-loaded", action="store_true")
    ap.add_argument("--cache", default=None)
    ap.add_argument("--env-a", default=None)
    ap.add_argument("--env-b", default=None)
    ap.add_argument("--json", default=None)
    opts = ap.parse_args()

    run_bench.check_toolchain()
    cache = Path(opts.cache or Path(tempfile.gettempdir()) / "kqvm-ab")
    cache.mkdir(parents=True, exist_ok=True)
    names = []
    for n in (n.strip() for n in opts.programs.split(",")):
        names += {"micro": MICRO_PROGRAMS, "real": REAL_PROGRAMS}.get(n, [n] if n else [])

    print(f"A = {opts.a}, B = {opts.b}, {opts.runs} interleaved rounds")
    vm_a, label_a = build_vm(opts.a, cache)
    vm_b, label_b = build_vm(opts.b, cache)
    print(f"  A: {label_a}  {vm_a}")
    print(f"  B: {label_b}  {vm_b}")
    build_dir = Path(tempfile.mkdtemp(prefix="ab-programs-", dir=str(cache)))
    if opts.env_a or opts.env_b:
        if not (opts.env_a and opts.env_b):
            die("--env-a and --env-b go together")
        side_programs = {}
        for side, env in (("A", opts.env_a), ("B", opts.env_b)):
            use_environment(env)
            (build_dir / side).mkdir()
            side_programs[side] = compile_programs(names, build_dir / side)
        programs = {name: (side_programs["A"][name], side_programs["B"][name]) for name in names}
    else:
        programs = {name: (load, load) for name, load in compile_programs(names, build_dir).items()}

    run_bench.check_machine_is_idle(opts.allow_loaded, "before")
    results = {}
    for name, (load_a, load_b) in programs.items():
        print(f"  running {name}...", flush=True)
        runs = {"A": [], "B": []}
        # One run of each side first, not counted: the first run of a program
        # reads its .kqx and its inputs from disk (measured: real_kqdis 13 % slower
        # in wall time on its first run, the same cycles).
        for side, vm, load in (("A", vm_a, load_a), ("B", vm_b, load_b)):
            run_once(vm, load, build_dir / "runs" / name / f"{side}-warmup")
        for i in range(opts.runs):
            for side in (("A", "B") if i % 2 == 0 else ("B", "A")):
                out = build_dir / "runs" / name / f"{side}{i}"
                runs[side].append(run_once(vm_a if side == "A" else vm_b, load_a if side == "A" else load_b, out))
        problems = []
        for side in ("A", "B"):
            exits = {r["exit"] for r in runs[side]}
            if len(exits) != 1:
                problems.append(f"{side}: exit status varies {sorted(exits)}")
        ea, eb = runs["A"][0]["exit"], runs["B"][0]["exit"]
        if ea != eb:
            problems.append(f"exit status differs: A {ea}, B {eb}")
        if name.startswith("real_") and (ea != 0 or eb != 0):
            problems.append(f"a real program failed (A {ea}, B {eb}): "
                            f"{(runs['A'][0]['stderr'] if ea else runs['B'][0]['stderr']).strip()[-300:]}")
        # The result is compared only where each side repeats its own: a
        # program that prints a time of its own (bench_gc) is checked by its
        # exit status alone. A real program must always repeat its own.
        out_a = {r["stdout"] for r in runs["A"]}
        out_b = {r["stdout"] for r in runs["B"]}
        stdout_checked = len(out_a) == 1 and len(out_b) == 1
        if name.startswith("real_") and not stdout_checked:
            problems.append("a real program's result varies from one run to the next")
        if stdout_checked and out_a != out_b:
            problems.append("output differs between A and B")
        sa, sb = summarize(runs["A"]), summarize(runs["B"])
        results[name] = {"A": sa, "B": sb, "exit": ea, "stdout_checked": stdout_checked,
                         "problems": problems}
    run_bench.check_machine_is_idle(opts.allow_loaded, "after")

    print()
    def verdict(d, sa, sb):
        if d is None:
            return "   "
        return "  ~" if abs(d) <= max(sa or 0, sb or 0) else "   "

    print(f"{'program':<12} {'A wall':>9} {'B wall':>9} {'wall':>7}    {'noise':>11}"
          f" {'cycles':>7}    {'noise':>11} {'instr':>7}")
    for name, r in results.items():
        if r["problems"]:
            print(f"{name:<12} NOT MEASURED: {'; '.join(r['problems'])}")
            continue
        a, b = r["A"], r["B"]
        dw = delta(a["wall_median"], b["wall_median"])
        dc = delta(a["cycles_median"], b["cycles_median"])
        cyc_noise = ("        n/a" if a["cycles_spread"] is None else
                     f"{a['cycles_spread']*100:4.1f}/{b['cycles_spread']*100:4.1f}%")
        print(f"{name:<12} {a['wall_median']*1000:7.1f}ms {b['wall_median']*1000:7.1f}ms {pct(dw)}"
              f"{verdict(dw, a['wall_spread'], b['wall_spread'])}"
              f" {a['wall_spread']*100:4.1f}/{b['wall_spread']*100:4.1f}%"
              f" {pct(dc)}{verdict(dc, a['cycles_spread'], b['cycles_spread'])} {cyc_noise:>11}"
              f" {pct(delta(a['instr_median'], b['instr_median']))}"
              f"{'' if r['stdout_checked'] else '  (exit status checked, output not)'}")
    print("\ndelta = (B - A) / A on the medians: negative is faster. noise = (max - min) / median "
          "of each side, A/B. '~' marks a delta inside the noise of either side: not a result.")

    if opts.json:
        Path(opts.json).write_text(json.dumps(
            {"a": label_a, "b": label_b, "runs": opts.runs, "platform": platform.platform(),
             "results": results}, indent=2, default=str))
        print(f"written: {opts.json}")
    return 1 if any(r["problems"] for r in results.values()) else 0


if __name__ == "__main__":
    sys.exit(main())
