"""The calling process's peak memory, for the worker-count rule of the installer's shader steps.

Why: the steps start one worker process per processor only while free memory holds them all; the rule's per-worker
figure is measured, not guessed (docs/dev/reference/setup-steps.md#the-memory-rule), and each worker reports its own
peak with its results. Standard library only: Windows GetProcessMemoryInfo (peak working set), POSIX getrusage.

Usage: peak_bytes() -> int (0 when the system does not say)
"""

from __future__ import annotations

import os
import sys


# doc: docs/dev/reference/setup-steps.md#the-memory-rule
def peak_bytes() -> int:
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        class Counters(ctypes.Structure):
            _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD), ("peak_ws", ctypes.c_size_t),
                        ("ws", ctypes.c_size_t), ("peak_paged", ctypes.c_size_t), ("paged", ctypes.c_size_t),
                        ("peak_nonpaged", ctypes.c_size_t), ("nonpaged", ctypes.c_size_t),
                        ("pagefile", ctypes.c_size_t), ("peak_pagefile", ctypes.c_size_t)]  # fmt: skip

        c = Counters()
        c.cb = ctypes.sizeof(c)
        k32 = ctypes.WinDLL("kernel32")
        k32.GetCurrentProcess.restype = wintypes.HANDLE
        info = ctypes.WinDLL("psapi").GetProcessMemoryInfo
        info.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD]   # the pseudo-handle -1 is pointer-wide
        ok = info(k32.GetCurrentProcess(), ctypes.byref(c), c.cb)
        return int(c.peak_ws) if ok else 0
    import resource

    kb = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    return kb if sys.platform == "darwin" else kb * 1024
