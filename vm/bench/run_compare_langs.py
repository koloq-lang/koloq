"""The 7 compare programs on kqvm, CPython, Lua 5.4, Lua 5.5, java -Xint, java (JIT).

usage: run_compare_langs.py <scale 1|10> <rounds> <out.json>
Runtimes: kqvm and kqc from PATH (KOLOQ_STD_LIB set), CPython = this interpreter, and
JAVA, JAVAC, LUA54, LUA55 from the environment (defaults: Homebrew openjdk@21, lua@5.4, lua);
bin/kqvm_proto (the frame-register prototype, `make bin/kqvm_proto`) when it exists; with
BETA_ROOT, another installed toolchain compiled and run as the column "beta".
Each round runs every runtime once per element, in turn (interleaved); the best time
of the rounds is kept, and the peak memory (maximum resident set size, read through
/usr/bin/time) of the round that gave it. Outputs must be identical across runtimes, or
the element fails.
"""
import json, os, platform, re, shutil, statistics, subprocess, sys, time
from pathlib import Path

CMP = Path(__file__).resolve().parent / "programs" / "compare"
KQVM = shutil.which("kqvm") or sys.exit("kqvm not on PATH")
PROTO = Path(__file__).resolve().parent.parent / "bin" / "kqvm_proto"
# BETA_ROOT: another installed toolchain (a devenv: bin/kqc, bin/kqvm, lib), compiled and run as a
# column of its own, "beta" (for instance the devenv of a published beta, to compare VMs)
BETA = Path(os.environ["BETA_ROOT"]) if os.environ.get("BETA_ROOT") else None
TIME = "/usr/bin/time"
TIME_FLAG = "-l" if platform.system() == "Darwin" else "-v"
KQC = shutil.which("kqc") or sys.exit("kqc not on PATH")
JAVA = os.environ.get("JAVA", "/opt/homebrew/opt/openjdk@21/bin/java")
JAVAC = os.environ.get("JAVAC", "/opt/homebrew/opt/openjdk@21/bin/javac")
LUA54 = os.environ.get("LUA54", "/opt/homebrew/opt/lua@5.4/bin/lua5.4")
LUA55 = os.environ.get("LUA55", "/opt/homebrew/bin/lua")
PY = sys.executable
WORK = Path(os.environ.get("TMPDIR", "/tmp").rstrip("/")) / "kqvm_compare_p9"
JCLS = Path(os.environ.get("TMPDIR", "/tmp").rstrip("/")) / "kqvm_compare_java"
SIZES = {"fib": 27, "loop": 5_000_000, "class": 500_000, "array": 1_000_000,
         "string": 1_000_000, "map": 300_000, "struct": 300_000}
JNAME = {"fib": "CmpFib", "loop": "CmpLoop", "class": "CmpClass", "array": "CmpArray",
         "string": "CmpString", "map": "CmpMap", "struct": "CmpStruct"}


def scaled(el, scale):
    if el == "fib":
        return SIZES[el] + {1: 0, 10: 5}[scale]   # fib grows ~1.6x per step: +5 is ~11x
    return SIZES[el] * scale


def build(el, n, root=None):
    work = WORK if root is None else WORK / "beta"
    work.mkdir(parents=True, exist_ok=True)
    name = f"cmp_{el}_{n}"
    (work / f"{name}.kq").write_text((CMP / f"cmp_{el}.kq").read_text().replace("__N__", str(n)))
    kqc, env = KQC, None
    if root is not None:
        kqc = str(root / "bin" / "kqc")
        env = dict(os.environ, KOLOQ_STD_LIB=str(root / "lib"), PATH=str(root / "bin") + os.pathsep + os.environ["PATH"])
    r = subprocess.run([kqc, f"{name}.kq", "-f", "--kqx", f"{name}.kqx"], cwd=work, capture_output=True, text=True, env=env)
    if r.returncode != 0:
        sys.exit(f"kqc failed for {name}: {r.stdout}{r.stderr}")
    return str(work / "output" / f"{name}.kqx")


RSS_RE = re.compile(r"(\d+)\s+maximum resident set size|Maximum resident set size \(kbytes\):\s+(\d+)")


def run(cmd):
    """Time and output of one run, and its peak memory in MB (None when /usr/bin/time is absent)."""
    timed = os.path.exists(TIME)
    t0 = time.perf_counter()
    r = subprocess.run(([TIME, TIME_FLAG] if timed else []) + cmd, capture_output=True, text=True)
    dt = time.perf_counter() - t0
    if r.returncode != 0:
        sys.exit(f"{cmd[0]} failed: {r.stderr[-300:]}")
    rss = None
    if timed:
        m = RSS_RE.search(r.stderr)
        if m:
            rss = int(m.group(1)) / 1048576 if m.group(1) else int(m.group(2)) / 1024
    return dt, r.stdout, rss


def main():
    scale, rounds, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    JCLS.mkdir(parents=True, exist_ok=True)
    subprocess.run([JAVAC, "-d", str(JCLS)] + [str(p) for p in sorted(CMP.glob("Cmp*.java"))], check=True)
    results = {}
    for el in SIZES:
        n = scaled(el, scale)
        kqx = build(el, n)
        cmds = {
            "kqvm": [KQVM, "--heap-size", "512M", kqx],
            "cpython": [PY, str(CMP / f"cmp_{el}.py"), str(n)],
            "lua5.4": [LUA54, str(CMP / f"cmp_{el}.lua"), str(n)],
            "lua5.5": [LUA55, str(CMP / f"cmp_{el}.lua"), str(n)],
            "java-Xint": [JAVA, "-Xint", "-cp", str(JCLS), JNAME[el], str(n)],
            "java-jit": [JAVA, "-cp", str(JCLS), JNAME[el], str(n)],
        }
        if PROTO.exists():
            cmds["proto"] = [str(PROTO), el, str(n)]
        if BETA is not None:
            cmds["beta"] = [str(BETA / "bin" / "kqvm"), "--heap-size", "512M", build(el, n, BETA)]
        times = {k: [] for k in cmds}
        rss = {k: [] for k in cmds}
        outputs = {}
        for _ in range(rounds):
            for k, cmd in cmds.items():
                dt, o, mb = run(cmd)
                times[k].append(dt)
                rss[k].append(mb)
                outputs[k] = o.strip()
        if len(set(outputs.values())) != 1:
            sys.exit(f"{el}: OUTPUTS DIFFER {outputs}")
        results[el] = {"n": n, "output": outputs["kqvm"],
                       "best": {k: min(v) for k, v in times.items()},
                       "median": {k: statistics.median(v) for k, v in times.items()},
                       "rss_mb": {k: (rss[k][v.index(min(v))] if rss[k][0] is not None else None) for k, v in times.items()}}
        b, m = results[el]["best"], results[el]["rss_mb"]
        print(f"{el:7} n={n:<9} " + "  ".join(f"{k}={b[k]:.3f}" + (f"/{m[k]:.1f}MB" if m[k] is not None else "") for k in cmds), flush=True)
    Path(out).write_text(json.dumps(results, indent=1))


main()
