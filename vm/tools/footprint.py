#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""
Per-module footprint of the C99 VM.

For each KQVM_ENABLE_<MODULE> flag, rebuilds `bin/kqvm` with that module OFF and
reports what the shipped binary loses. That is the DIFFERENTIAL method, chosen
because it answers the question an MCU target actually asks --
"what do I save by turning this off" -- rather than "how big is this .o", which
is a different number once LTO and dead-stripping have run.

Its one honest caveat, printed with the table: the rows DO NOT SUM to the total.
Under -flto the compiler inlines across module boundaries and drops whatever no
longer has a caller, so removing two modules is not the sum of removing each.
Read a row as "this module's marginal cost, everything else present", never as a
slice of a pie.

Two traps this tool exists to avoid, both hit by hand first:
  - `make` does not track CFLAGS changes, so a rebuild MUST be forced (-B).
    Without it every row reads a delta of zero, which looks plausible.
  - a failed build leaves the PREVIOUS binary in bin/, so a size read after a
    failure silently measures the wrong thing. Every build here is checked, and
    the binary is removed first.

Usage:  python3 tools/footprint.py [--json out.json]
"""

import argparse
import json
import os
import platform
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
C99 = os.path.dirname(HERE)
BIN = os.path.join(C99, "bin", "kqvm")

# Extra flags a module needs its dependents turned off with. `fs.open` registers
# its handle in `io`'s table, so KQVM_ENABLE_IO=0 alone is refused by the
# #error in kqvm_config.h -- the row is therefore "io, and fs with it", and says so.
# Same for the character names, which are `unicode` natives: UNICODE=0 with
# UNICODE_NAMES left at 1 is refused for the same reason.
IMPLIES = {"IO": ["FS"], "UNICODE": ["UNICODE_NAMES"]}


def enable_flags():
    """Every KQVM_ENABLE_<MODULE> the config declares, minus the build MODES."""
    cfg = os.path.join(C99, "include", "kqvm", "kqvm_config.h")
    with open(cfg) as fh:
        names = sorted(set(re.findall(r"#ifndef KQVM_ENABLE_([A-Z0-9_]+)", fh.read())))
    return [n for n in names if n not in ("DEBUG", "OPCODE_PROFILE")]


def build(extra=""):
    """Force a rebuild, and refuse to report on a binary a failed build left."""
    if os.path.exists(BIN):
        os.remove(BIN)
    r = subprocess.run(
        ["make", "-s", "-B", "bin/kqvm", "KQVM_EXTRA_CFLAGS=" + extra],
        cwd=C99, capture_output=True, text=True,
    )
    if r.returncode != 0 or not os.path.exists(BIN):
        return None, (r.stderr or r.stdout).strip().splitlines()[:2]
    return measure(), None


def measure():
    """file size, plus the segment split that matters to an embedded target:
    code and read-only data go to flash, writable data to RAM."""
    out = {"file": os.path.getsize(BIN)}
    r = subprocess.run(["size", "-m", BIN], capture_output=True, text=True)
    if r.returncode == 0 and "Segment" in r.stdout:          # macOS
        for seg, key in (("__TEXT", "text_seg"), ("__DATA_CONST", "data_const"), ("__DATA", "data")):
            m = re.search(r"^Segment %s: (\d+)" % re.escape(seg), r.stdout, re.M)
            out[key] = int(m.group(1)) if m else 0
        def section(name):
            return sum(int(x) for x in
                       re.findall(r"^\tSection %s: (\d+)" % re.escape(name), r.stdout, re.M))
        out["code"] = section("__text")
        # Read-only data: the constant tables and string literals. This is where
        # a data-heavy module actually lives -- `unicode` is 8.9 KB of code and
        # ~2 MB of tables -- and it is invisible in a code-only reading.
        out["rodata"] = section("__const") + section("__cstring")
    else:                                                     # Berkeley `size`
        r = subprocess.run(["size", BIN], capture_output=True, text=True)
        nums = re.findall(r"\d+", r.stdout.splitlines()[-1]) if r.returncode == 0 else []
        out["code"], out["data"] = (int(nums[0]), int(nums[1])) if len(nums) >= 2 else (0, 0)
        out["text_seg"], out["data_const"], out["rodata"] = out["code"], 0, 0
    out["flash"] = out.get("text_seg", 0) + out.get("data_const", 0)
    return out


def main():
    # measure() reads Mach-O segments; elsewhere it falls back to Berkeley
    # `size`, whose `text` lumps code and constants together and leaves
    # `rodata` at zero: a wrong table, printed without a warning. Refuse, as
    # rss.py does; the platform variants reuse build() and the flags.
    if platform.system() != "Darwin":
        sys.exit("this is the macOS tool: on Linux run tools/footprint_linux.py, "
                 "on Windows tools/footprint_windows.py")
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", help="also write the raw numbers here")
    args = ap.parse_args()

    print("Building the full VM as the baseline...", file=sys.stderr)
    full, err = build()
    if full is None:
        sys.exit("baseline build failed: %s" % err)

    rows, failures = [], []
    flags = enable_flags()
    for i, mod in enumerate(flags, 1):
        extra = " ".join(["-DKQVM_ENABLE_%s=0" % m for m in [mod] + IMPLIES.get(mod, [])])
        print("  [%2d/%d] %s" % (i, len(flags), mod), file=sys.stderr)
        got, err = build(extra)
        if got is None:
            failures.append((mod, err))
            continue
        rows.append({
            "module": mod + (" (+%s)" % ",".join(IMPLIES[mod]).lower() if mod in IMPLIES else ""),
            "file": full["file"] - got["file"],
            "flash": full["flash"] - got["flash"],
            "code": full["code"] - got["code"],
            "rodata": full["rodata"] - got["rodata"],
        })

    build()  # leave bin/kqvm as the real thing, not the last variant
    rows.sort(key=lambda r: -(r["code"] + r["rodata"]))

    print()
    print("Per-module footprint — differential, one full rebuild per module")
    print("Baseline: %s on disk — %s code (__text) + %s read-only data"
          % (f"{full['file']:,}", f"{full['code']:,}", f"{full['rodata']:,}"))
    print()
    print("`code` and `rodata` are the honest columns. `file` is page-quantised")
    print("(16 KB here), so it UNDERSTATES a module that fits in existing padding:")
    print("`regex` reads 832 bytes on disk and removes 7.4 KB of code.")
    print()
    print("| module | code | read-only data | total | on disk |")
    print("|---|---:|---:|---:|---:|")
    for r in rows:
        print("| `%s` | %s | %s | **%s** | %s |" % (r["module"].lower(),
              f"{r['code']:,}", f"{r['rodata']:,}", f"{r['code'] + r['rodata']:,}",
              f"{r['file']:,}"))
    tot = sum(r["code"] + r["rodata"] for r in rows)
    base = full["code"] + full["rodata"]
    print()
    print()
    print("Rows sum to %s of %s code+rodata (%.0f%%). They are NOT a partition:"
          % (f"{tot:,}", f"{base:,}", 100.0 * tot / base))
    print("under -flto each row is a MARGINAL cost measured with everything else")
    print("present, so they neither sum to the whole nor compose when combined.")
    if failures:
        print()
        print("Builds that failed (a flag that cannot be turned off is a defect,")
        print("not a zero-cost module):")
        for mod, err in failures:
            print("  %-14s %s" % (mod, err[0] if err else ""))

    if args.json:
        with open(args.json, "w") as fh:
            json.dump({"baseline": full, "rows": rows,
                       "failures": [m for m, _ in failures]}, fh, indent=1)
        print("\nraw numbers -> %s" % args.json)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
