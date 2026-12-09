#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""Per-module footprint of the C99 VM on WINDOWS.

The Windows variant of tools/footprint.py (the tooling may have a variant per
platform, as long as it produces the same columns). Same DIFFERENTIAL method -- for each KQVM_ENABLE_<MODULE>, rebuild
`kqvm.exe` with that module OFF and report what the binary loses -- the same
flags and the same IMPLIES pairs (both taken from footprint.py), and the same
table: module | code | read-only data | total | on disk.

What the columns are here, read from the PE section headers (VirtualSize):
  code            .text
  read-only data  .rdata -- constant tables and string literals, where a
                  data-heavy module lives (`unicode`)
  on disk         the file size, quantised by the 512-byte file alignment
                  (macOS: 16 KB pages), so it understates far less than there.

Two differences with the macOS numbers, both in the output too:
  - MSVC's Release build here has no link-time code generation (no /GL), where
    the Makefile builds with -flto. Rows therefore come much closer to summing
    to the total than on macOS -- and the absolute numbers are a different
    compiler's: compare Windows rows with Windows rows.
  - .rdata also holds the import tables and the PE's own metadata, a few KB
    that do not move with any module.

Every build goes to its own fresh tree (vm/build/footprint/<name>), so no
row can read a binary another row's flags produced, and a failed build is
reported as a failure, never measured.

Usage (Git Bash, environment sourced):  python vm/tools/footprint_windows.py [--json out.json]
"""
import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
C99 = HERE.parent
sys.path.insert(0, str(HERE))
import footprint  # noqa: E402  -- enable_flags() and IMPLIES: the same rows as macOS

CMAKE_WIN = C99 / "build" / "cmake_windows.sh"
TREES = C99 / "build" / "footprint"


def pe_sections(path):
    """{section name: VirtualSize} of a PE image."""
    data = Path(path).read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        sys.exit(f"{path} is not a PE executable")
    count = struct.unpack_from("<H", data, pe + 6)[0]
    optional = struct.unpack_from("<H", data, pe + 20)[0]
    table = pe + 24 + optional
    out = {}
    for i in range(count):
        entry = table + 40 * i
        name = data[entry:entry + 8].rstrip(b"\0").decode("ascii", "replace")
        out[name] = out.get(name, 0) + struct.unpack_from("<I", data, entry + 8)[0]
    return out


def measure(exe):
    sections = pe_sections(exe)
    return {
        "file": os.path.getsize(exe),
        "code": sections.get(".text", 0),
        "rodata": sections.get(".rdata", 0),
        "data": sections.get(".data", 0),
    }


def build(name, definitions):
    """Builds kqvm.exe in a fresh tree with `definitions` (a list of NAME=VALUE);
    (measurement, None) or (None, error lines)."""
    tree = TREES / name
    if tree.exists():
        shutil.rmtree(tree)
    args = ["bash", str(CMAKE_WIN), str(C99), str(tree)]
    if definitions:
        args.append("-DKQVM_EXTRA_DEFINITIONS=" + ",".join(definitions))
    args += ["--", "kqvm"]
    r = subprocess.run(args, capture_output=True, text=True)
    exe = tree / "kqvm.exe"
    if r.returncode != 0 or not exe.exists():
        lines = [l for l in (r.stdout + r.stderr).splitlines() if "error" in l.lower()]
        return None, lines[:2] or ["build failed"]
    return measure(exe), None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", help="also write the raw numbers here")
    ap.add_argument("--keep-trees", action="store_true", help="keep build/footprint/* afterwards")
    args = ap.parse_args()

    print("Building the full VM as the baseline...", file=sys.stderr)
    full, err = build("full", [])
    if full is None:
        sys.exit("baseline build failed: %s" % err)

    rows, failures = [], []
    flags = footprint.enable_flags()
    for i, mod in enumerate(flags, 1):
        defs = ["KQVM_ENABLE_%s=0" % m for m in [mod] + footprint.IMPLIES.get(mod, [])]
        print("  [%2d/%d] %s" % (i, len(flags), mod), file=sys.stderr)
        got, err = build(mod.lower(), defs)
        if got is None:
            failures.append((mod, err))
            continue
        rows.append({
            "module": mod + (" (+%s)" % ",".join(footprint.IMPLIES[mod]).lower() if mod in footprint.IMPLIES else ""),
            "file": full["file"] - got["file"],
            "code": full["code"] - got["code"],
            "rodata": full["rodata"] - got["rodata"],
        })
    rows.sort(key=lambda r: -(r["code"] + r["rodata"]))

    print()
    print("Per-module footprint (Windows ARM64, MSVC) -- differential, one full rebuild per module")
    print("Baseline: %s on disk -- %s code (.text) + %s read-only data (.rdata)"
          % (f"{full['file']:,}", f"{full['code']:,}", f"{full['rodata']:,}"))
    print()
    print("`code` and `rodata` are read from the PE section headers. `on disk` is")
    print("quantised by the 512-byte file alignment. Compare these rows with each")
    print("other, not with macOS's: another compiler, and no link-time optimisation.")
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
    print("Rows sum to %s of %s code+rodata (%.0f%%). Each row is still a MARGINAL"
          % (f"{tot:,}", f"{base:,}", 100.0 * tot / base))
    print("cost, measured with everything else present; .rdata also holds the import")
    print("tables and PE metadata, which no module removes.")
    if failures:
        print()
        print("Builds that failed (a flag that cannot be turned off is a defect,")
        print("not a zero-cost module):")
        for mod, err in failures:
            print("  %-14s %s" % (mod, err[0] if err else ""))

    if args.json:
        with open(args.json, "w", newline="\n") as fh:
            json.dump({"baseline": full, "rows": rows,
                       "failures": [m for m, _ in failures]}, fh, indent=1)
        print("\nraw numbers -> %s" % args.json)
    if not args.keep_trees:
        shutil.rmtree(TREES, ignore_errors=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
