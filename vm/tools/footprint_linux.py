#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""Per-module footprint of the C99 VM on LINUX.

The Linux variant of tools/footprint.py (the tooling may have a variant per
platform, as long as it produces the same columns). Same DIFFERENTIAL method and the same build -- footprint.build(): the
Makefile's `bin/kqvm`, -flto as on macOS, forced with -B, the binary removed
first so a failed build is never measured -- the same flags and IMPLIES pairs,
and the same table: module | code | read-only data | total | on disk.

footprint.py itself does not stop on Linux, it falls back to Berkeley `size`,
whose `text` lumps code and constants together and leaves `rodata` at zero: a
silent wrong table. Here the columns are read from the ELF section headers:
  code            .text
  read-only data  .rodata -- constant tables and string literals, where a
                  data-heavy module lives (`unicode`); macOS's __const +
                  __cstring
  on disk         the file size, quantised by the segment alignment: 64 KB on
                  aarch64 (macOS: 16 KB pages), so a row can read -65,000 or 0
                  for a few KB of code

Under gcc's -flto a small module can read NEGATIVE code: removing it changes
which functions are inlined where (one caller fewer), and the binary grows.
clang, as on macOS, does this far less. The CC environment variable picks the
compiler (CC=clang), as for `make`.

Usage (environment sourced):  python3 vm/tools/footprint_linux.py [--json out.json]
"""
import argparse
import json
import os
import platform
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import footprint  # noqa: E402  -- build(), enable_flags() and IMPLIES: the same rows as macOS


def elf_sections(path):
    """{section name: size} of a 64-bit little-endian ELF file."""
    data = Path(path).read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        sys.exit(f"{path} is not a 64-bit little-endian ELF file")
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    def header(i):
        base = shoff + i * shentsize
        name, = struct.unpack_from("<I", data, base)
        offset, size = struct.unpack_from("<QQ", data, base + 24)
        return name, offset, size
    _, names_off, _ = header(shstrndx)
    out = {}
    for i in range(shnum):
        name_off, _, size = header(i)
        end = data.index(b"\0", names_off + name_off)
        name = data[names_off + name_off:end].decode("ascii", "replace")
        out[name] = out.get(name, 0) + size
    return out


def measure():
    """Replaces footprint.measure for footprint.build: the ELF's sections."""
    sections = elf_sections(footprint.BIN)
    return {
        "file": os.path.getsize(footprint.BIN),
        "code": sections.get(".text", 0),
        "rodata": sections.get(".rodata", 0),
        "data": sections.get(".data", 0) + sections.get(".data.rel.ro", 0),
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", help="also write the raw numbers here")
    args = ap.parse_args()
    footprint.measure = measure  # footprint.build() measures with this

    print("Building the full VM as the baseline...", file=sys.stderr)
    full, err = footprint.build()
    if full is None:
        sys.exit("baseline build failed: %s" % err)

    rows, failures = [], []
    flags = footprint.enable_flags()
    for i, mod in enumerate(flags, 1):
        extra = " ".join(["-DKQVM_ENABLE_%s=0" % m for m in [mod] + footprint.IMPLIES.get(mod, [])])
        print("  [%2d/%d] %s" % (i, len(flags), mod), file=sys.stderr)
        got, err = footprint.build(extra)
        if got is None:
            failures.append((mod, err))
            continue
        rows.append({
            "module": mod + (" (+%s)" % ",".join(footprint.IMPLIES[mod]).lower() if mod in footprint.IMPLIES else ""),
            "file": full["file"] - got["file"],
            "code": full["code"] - got["code"],
            "rodata": full["rodata"] - got["rodata"],
        })

    footprint.build()  # leave bin/kqvm as the real thing, not the last variant
    rows.sort(key=lambda r: -(r["code"] + r["rodata"]))

    print()
    print("Per-module footprint (Linux %s, %s) -- differential, one full rebuild per module"
          % (platform.machine(), os.environ.get("CC", "cc")))
    print("Baseline: %s on disk -- %s code (.text) + %s read-only data (.rodata)"
          % (f"{full['file']:,}", f"{full['code']:,}", f"{full['rodata']:,}"))
    print()
    print("`code` and `rodata` are read from the ELF section headers, and are the")
    print("honest columns. `on disk` is quantised by the 64 KB segment alignment of")
    print("aarch64. A negative row is -flto inlining differently without the module.")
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
    if platform.system() != "Linux":
        sys.exit("this is the Linux variant; on macOS run tools/footprint.py")
    sys.exit(main())
