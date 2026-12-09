#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""RAM footprint (peak RSS) of the C99 VM on LINUX.

The Linux variant of tools/rss.py (the tooling may have a variant per
platform, as long as it produces the same columns). The REPORT is rss.py's own -- same five sections, same rows, same
exit-code checks (read its TRAP note) -- only the sampler differs. And where a
number does not mean the same thing as on macOS, its label says so:

  peak RSS     "Maximum resident set size" of `/usr/bin/time -v`: the most
               physical pages the program ever had resident. The same
               definition as macOS's (`time -l`) -- but in KILOBYTES on Linux
               (macOS reports bytes), converted here.
  peak anon    the highest RssAnon seen in /proc/<pid>/status, polled every
               millisecond while the child runs: its private anonymous memory.
               The closest Linux has to macOS's "peak footprint" (phys_footprint:
               private dirty + compressed), but NOT the same number, and a
               SAMPLED one: a peak shorter than the polling interval is missed,
               so it is a lower bound. The kernel keeps no peak of it.
  RO segments  the executable's non-writable PT_LOAD segments (code and
               constants), from its ELF program headers: the counterpart of
               macOS's __TEXT segment.

TRAP, the reason for `/usr/bin/time` rather than wait4() on the child itself.
Linux carries the peak RSS of a process's image ACROSS execve (exec_mmap saves
the old mm's high-water mark): a child this script spawns starts as a copy of
the Python interpreter, so its ru_maxrss can never be below Python's ~22 MB, and
its RssAnon before the exec is Python's. The first version of this sampler did
exactly that and reported a 22.73 MB floor, the same to the byte for programs
that do very different work. `time` is a small C program: the copy the program
starts from weighs a megabyte or two, well under any VM run.

Usage (environment sourced, tools built):
    python3 vm/tools/rss_linux.py
"""
import os
import platform
import re
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rss  # noqa: E402  -- the report, and die()


MAXRSS_KB_RE = re.compile(r"Maximum resident set size \(kbytes\):\s*(\d+)")
TIME = "/usr/bin/time"


def _rss_anon(pid):
    """RssAnon of `pid` in bytes, or None once it is gone (or a zombie)."""
    try:
        with open(f"/proc/{pid}/status") as f:
            for line in f:
                if line.startswith("RssAnon:"):
                    return int(line.split()[1]) * 1024
    except OSError:
        pass
    return None


def _measured_child(time_pid):
    """The pid of the program `time` runs, once it has exec'd (before, it is a
    copy of `time`, whose memory is not the program's), else None."""
    try:
        with open(f"/proc/{time_pid}/task/{time_pid}/children") as f:
            children = f.read().split()
        for child in children:
            if os.path.realpath(f"/proc/{child}/exe") != os.path.realpath(TIME):
                return int(child)
    except OSError:
        pass
    return None


def peak_rss(cmd, expect_exit=0, runs=3):
    """Returns (peak_rss, peak_anon, stdout) for `cmd`, each the max over
    `runs` repetitions. Exit-code checked, as in rss.peak_rss -- see rss.py's
    TRAP note -- and `time` exits with the program's own status."""
    rss_values, anon_values, out = [], [], ""
    for _ in range(runs):
        p = subprocess.Popen([TIME, "-v"] + [str(c) for c in cmd], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
        # The pipes are drained by threads so a chatty child cannot block on a
        # full pipe while this loop polls /proc.
        chunks = {"out": [], "err": []}

        def drain(stream, key):
            chunks[key].append(stream.read())

        readers = [threading.Thread(target=drain, args=(p.stdout, "out")),
                   threading.Thread(target=drain, args=(p.stderr, "err"))]
        for t in readers:
            t.start()
        anon = 0
        child = None
        while p.poll() is None:
            if child is None:
                child = _measured_child(p.pid)
            if child is not None:
                sample = _rss_anon(child)
                if sample is not None and sample > anon:
                    anon = sample
            time.sleep(0.001)
        for t in readers:
            t.join()
        stdout, stderr = "".join(chunks["out"]), "".join(chunks["err"])
        if p.returncode != expect_exit:
            rss.die(f"{' '.join(str(c) for c in cmd)}\n  exited {p.returncode}, expected "
                    f"{expect_exit}. NOT a measurement -- refusing to report a number for a "
                    f"run that did not do the work.\n  stderr: {stderr[-600:]}")
        found = MAXRSS_KB_RE.findall(stderr)
        if not found:
            rss.die(f"could not find 'Maximum resident set size' in {TIME} -v output for "
                    f"{' '.join(str(c) for c in cmd)}:\n{stderr[-600:]}")
        rss_values.append(int(found[-1]) * 1024)  # kilobytes on Linux
        anon_values.append(anon)
        out = stdout
    return max(rss_values), max(anon_values), out


def readonly_segments_size(binary):
    """Memory size of the ELF's non-writable PT_LOAD segments."""
    data = Path(binary).read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        rss.die(f"{binary} is not a 64-bit little-endian ELF executable")
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    total = 0
    for i in range(phnum):
        p_type, p_flags = struct.unpack_from("<II", data, phoff + i * phentsize)
        p_memsz = struct.unpack_from("<Q", data, phoff + i * phentsize + 40)[0]
        if p_type == 1 and not (p_flags & 2):  # PT_LOAD, no PF_W
            total += p_memsz
    return total


LINUX = {
    "peak": peak_rss,
    "text_size": readonly_segments_size,
    "rss": "peak RSS",
    "fp": "peak anon",
    "text": "RO",
    "kqvm": rss.C99_DIR / "bin" / "kqvm",
    "notes": [
        "Linux sampler (tools/rss_linux.py): 'peak RSS' = /usr/bin/time -v's maximum",
        "resident set size, the same definition as macOS's; 'peak anon' = RssAnon sampled",
        "every 1 ms, a lower bound -- NOT macOS's peak footprint. See this tool's docstring.",
    ],
}


if __name__ == "__main__":
    if platform.system() != "Linux":
        rss.die("this is the Linux sampler; on macOS run tools/rss.py")
    rss.main(LINUX)
