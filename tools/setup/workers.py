"""Setup's shared budget for code generation, compilation, shaders and Vulkan.

The window, the disk scanner and other applications need CPU time and memory even on a fast machine. Each
step checks memory again. Count commit as well as the resident pages of the largest measured processes.
doc: docs/dev/reference/setup-steps.md#the-memory-rule

Usage: count(cpus, available_bytes, per_worker_bytes) -> workers (at least 1)
"""

from __future__ import annotations

MIB = 1 << 20
RESERVE = 1536 * MIB
LIFT_WORKER = 896 * MIB
COMPILE_WORKER = 384 * MIB
EXTRACT_WORKER = 1024 * MIB
TRANSLATE_WORKER = 512 * MIB


def cpu_budget(cpus: int, requested: int | None, windows: bool) -> int:
    """At most three quarters of the usable logical CPUs. --jobs can lower this ceiling."""
    slots = max(1, cpus * 3 // 4)
    if windows:
        slots = min(slots, 61)   # ProcessPoolExecutor on Windows
    return min(slots, requested) if requested else slots


def graphics_threads(slots: int) -> int:
    """Two simultaneous Vulkan pools (modules, pipelines), plus one motion worker."""
    return max(1, min(6, (slots - 1) // 2))


def readers(slots: int, cpus: int, available: int | None) -> int:
    """Disk and antivirus work share the processors with the file readers."""
    if available is None or available < 2 * 1024 * MIB:
        return 1
    return max(1, min(slots, cpus // 2, 8))


# doc: docs/dev/reference/setup-steps.md#the-memory-rule
def count(cpus: int, available: int | None, per_worker: int, reserve: int = RESERVE) -> int:
    """Leave at least a quarter of available memory and at least reserve bytes. Always allow one worker."""
    if available is None:
        return max(1, min(cpus, 4))
    budget = min(available - reserve, available * 3 // 4)
    return max(1, min(cpus, budget // per_worker))
