#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""Adds up the JSON lines written by the compiler's typed-memory instrument
(KOLOQ_TYPED_MEM=count KOLOQ_TYPED_MEM_OUT=<file>, one line per emission
site and opcode per compiler process) and prints the inventory of untyped
register-based memory operands, heaviest emission site first.

    KOLOQ_TYPED_MEM=count KOLOQ_TYPED_MEM_OUT=/tmp/typed_mem.jsonl \\
        build/build.sh stdlib tools
    python3 build/typed_mem_report.py /tmp/typed_mem.jsonl
"""
import collections
import json
import sys


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    by_site = collections.Counter()
    by_opcode = collections.Counter()
    by_file = collections.Counter()
    with open(sys.argv[1], encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            row = json.loads(line)
            by_site[(row["site"], row["opcode"])] += row["n"]
            by_opcode[row["opcode"]] += row["n"]
            by_file[row["site"].split(":")[0]] += row["n"]
    total = sum(by_site.values())
    print(f"{total} untyped register-based memory operands, {len(by_site)} emission sites\n")
    print(f"{'count':>8}  {'cumul %':>7}  {'opcode':<14} site")
    cumul = 0
    for (site, opcode), n in by_site.most_common():
        cumul += n
        print(f"{n:>8}  {100 * cumul / total:>6.1f}%  {opcode:<14} {site}")
    print("\nby opcode:")
    for opcode, n in by_opcode.most_common():
        print(f"{n:>8}  {opcode}")
    print("\nby file:")
    for name, n in by_file.most_common():
        print(f"{n:>8}  {name}")


if __name__ == "__main__":
    main()
