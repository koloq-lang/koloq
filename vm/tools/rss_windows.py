#!/usr/bin/env python3
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
"""RAM footprint (peak working set) of the C99 VM on WINDOWS.

The Windows variant of tools/rss.py (the tooling may have a variant per
platform, as long as it produces the same columns). The REPORT is rss.py's own -- same five sections, same rows, same
exit-code checks (read its TRAP note) -- only the sampler differs. And where a
number does not mean the same thing as on macOS, its label says so:

  peak WS      PeakWorkingSetSize (GetProcessMemoryInfo, after exit): the most
               physical pages the process ever had resident, private + shared +
               file-backed. Windows' counterpart of macOS's "maximum resident set
               size", the same definition. Compare it with macOS's "peak RSS".
  peak commit  PeakPagefileUsage: the most PRIVATE memory ever committed. NOT
               macOS's "peak footprint" (phys_footprint: dirty + compressed).
               Committed memory need not be touched, so this can exceed what is
               resident; do not put it in the same column as macOS's number.
  .text+.rdata the executable's read-only image sections, from its PE headers:
               code and constants, the counterpart of macOS's __TEXT segment.

Each process is measured directly. That matters for the reference `kqdis`: the
`kqdis.exe` pip generates is a LAUNCHER that starts python.exe as a child, so
measuring it would report the launcher's few hundred kilobytes. And the same
holds one level down: a venv's own Scripts\\python.exe is a redirector that
starts the base interpreter as a child (6.6 MB measured, for a run whose real
interpreter is far bigger). Section 5 therefore runs kqdis.main() in the BASE
interpreter (sys._base_executable), told about the venv through
__PYVENV_LAUNCHER__ -- exactly what the redirector itself does.

Usage (Git Bash, environment sourced, tools built):
    python vm/tools/rss_windows.py
"""
import ctypes
import os
import platform
import struct
import subprocess
import sys
from ctypes import wintypes
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rss  # noqa: E402  -- the report, and die()


class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("PageFaultCount", wintypes.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
    ]


def _memory_counters(process_handle):
    counters = PROCESS_MEMORY_COUNTERS()
    counters.cb = ctypes.sizeof(counters)
    get = ctypes.windll.kernel32.K32GetProcessMemoryInfo
    get.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS), wintypes.DWORD]
    get.restype = wintypes.BOOL
    if not get(process_handle, ctypes.byref(counters), counters.cb):
        rss.die("GetProcessMemoryInfo failed (Windows error %d)" % ctypes.GetLastError())
    return counters


def peak_ws(cmd, expect_exit=0, runs=3):
    """Returns (peak_working_set, peak_commit, stdout) for `cmd`, each the max
    over `runs` repetitions. The process handle outlives the process, so the
    counters are read after exit: the peak covers the whole run. Exit-code
    checked, as in rss.peak_rss -- see rss.py's TRAP note."""
    ws_values, commit_values, out = [], [], ""
    for _ in range(runs):
        p = subprocess.Popen([str(c) for c in cmd], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
        stdout, stderr = p.communicate()
        if p.returncode != expect_exit:
            rss.die(f"{' '.join(str(c) for c in cmd)}\n  exited {p.returncode}, expected "
                    f"{expect_exit}. NOT a measurement -- refusing to report a number for a "
                    f"run that did not do the work.\n  stderr: {stderr[-600:]}")
        counters = _memory_counters(int(p._handle))
        ws_values.append(counters.PeakWorkingSetSize)
        commit_values.append(counters.PeakPagefileUsage)
        out = stdout
    return max(ws_values), max(commit_values), out


def readonly_image_size(binary):
    """Virtual size of the PE image's .text and .rdata sections."""
    data = Path(binary).read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        rss.die(f"{binary} is not a PE executable")
    sections, optional_size = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    table = pe + 24 + optional_size
    total = 0
    for i in range(sections):
        name = data[table + 40 * i: table + 40 * i + 8].rstrip(b"\0")
        if name in (b".text", b".rdata"):
            total += struct.unpack_from("<I", data, table + 40 * i + 8)[0]  # VirtualSize
    return total


WINDOWS = {
    "peak": peak_ws,
    "text_size": readonly_image_size,
    "rss": "peak WS",
    "fp": "peak commit",
    "text": ".text+.rdata",
    "kqvm": rss.C99_DIR / "build" / "win" / "kqvm.exe",
    # The console-script entry point, run by the BASE interpreter -- see the
    # docstring -- and not `-m`: kqdis.py's own __main__ block is a developer
    # scaffold with hard-coded test paths.
    "py_kqdis": [getattr(sys, "_base_executable", sys.executable), "-c",
               "import sys; from koloq.disasm.cli.kqa import main; sys.exit(main())"],
    "notes": [
        "Windows sampler (tools/rss_windows.py): 'peak WS' = PeakWorkingSetSize, the same",
        "definition as macOS's peak RSS; 'peak commit' = PeakPagefileUsage, private memory",
        "committed -- NOT macOS's peak footprint. See this tool's docstring.",
    ],
}


if __name__ == "__main__":
    if platform.system() != "Windows":
        rss.die("this is the Windows sampler; on macOS run tools/rss.py")
    os.environ.setdefault("PYTHONUTF8", "1")
    # The base interpreter runs section 5's kqdis: point it at this venv, as the
    # venv's python.exe redirector would (see the docstring).
    if getattr(sys, "_base_executable", sys.executable) != sys.executable:
        os.environ["__PYVENV_LAUNCHER__"] = sys.executable
    rss.main(WINDOWS)
