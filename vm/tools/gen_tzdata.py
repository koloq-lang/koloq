#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""Generates `tzdata.dat`, the IANA time-zone database the standard library
ships for platforms that have none of their own (Windows today).

Where the data comes from. The `tzdata` PyPI package, pinned below: the very
files CPython's own `zoneinfo` falls back to on a system without an IANA
database. A system
`/usr/share/zoneinfo` was the alternative and was rejected: its
content depends on the OS release, and it does not exist on Windows, where
the file is needed.

When it is used. Only where NO system zoneinfo directory exists -- the
rule tz_natives.c applies. macOS and Linux read their own database;
there the file is installed but never opened.

Layout (all little-endian, matching unicode_names.dat and the `.kqx`):

  magic        8   "KQTZDAT\\0"
  format_ver   u32 = 1
  iana_ver    16   NUL-padded, e.g. "2026d"
  n_zones      u32
  names_size   u32
  index        n_zones x {name_off, name_len, data_off, data_len}  (u32 each)
               sorted by name bytes; name_off is relative to the names blob,
               data_off is absolute
  names        the zone names, concatenated, no separators
  data         each zone's TZif file, byte for byte

Uncompressed on purpose (2026-10-01): 345 KB against 71 KB with zlib, but a
lookup reads the index and ONE zone with a seek -- no zlib dependency for
`datetime`, no decompressed copy kept in memory.

Usage (one-shot; the output is committed, not regenerated at build time):

    pip install tzdata==2026.4
    python3 vm/tools/gen_tzdata.py std/datetime/resources/tzdata.dat

Moving to a newer IANA release: bump TZDATA_VERSION, regenerate, commit.
"""
import importlib.resources
import struct
import sys

TZDATA_VERSION = "2026.4"  # the PyPI release; its IANA_VERSION goes in the header

MAGIC = b"KQTZDAT\0"
FORMAT = 1
HEADER = 8 + 4 + 16 + 4 + 4
INDEX_ENTRY = 16


def load_zones():
    import tzdata

    if tzdata.__version__ != TZDATA_VERSION:
        sys.exit(f"tzdata {tzdata.__version__} installed, {TZDATA_VERSION} expected "
                 f"(pip install tzdata=={TZDATA_VERSION})")
    root = importlib.resources.files("tzdata")
    names = root.joinpath("zones").read_text(encoding="ascii").split()
    zones = []
    for name in names:
        data = root.joinpath("zoneinfo", *name.split("/")).read_bytes()
        if data[:4] != b"TZif":
            sys.exit(f"{name}: not a TZif file")
        zones.append((name.encode("ascii"), data))
    zones.sort(key=lambda z: z[0])
    return tzdata.IANA_VERSION, zones


def emit(path, iana_version, zones):
    names_blob = b"".join(name for name, _ in zones)
    data_start = HEADER + len(zones) * INDEX_ENTRY + len(names_blob)
    index, name_off, data_off = b"", 0, data_start
    for name, data in zones:
        index += struct.pack("<IIII", name_off, len(name), data_off, len(data))
        name_off += len(name)
        data_off += len(data)
    ver = iana_version.encode("ascii")
    assert len(ver) < 16
    header = MAGIC + struct.pack("<I", FORMAT) + ver.ljust(16, b"\0") + \
        struct.pack("<II", len(zones), len(names_blob))
    with open(path, "wb") as f:
        f.write(header + index + names_blob)
        for _, data in zones:
            f.write(data)
    return data_off


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: gen_tzdata.py <out/tzdata.dat>")
    iana_version, zones = load_zones()
    size = emit(sys.argv[1], iana_version, zones)
    print(f"{sys.argv[1]}: IANA {iana_version}, {len(zones)} zones, {size} bytes")


if __name__ == "__main__":
    main()
