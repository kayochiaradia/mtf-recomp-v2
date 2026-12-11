"""How many worker processes a shader step starts: one per processor, as long as free memory holds them.

Why: the shader extraction and the translator start a process per worker, each holding its own copy of the
decoder's tables and the shader it works on; on a PC with many processors and little memory, one per processor
would page. The per-worker figures are the largest peak a worker reached in the measured run
(docs/dev/reference/setup-steps.md#the-memory-rule), rounded up; RESERVE is left to the system and the game's other
programs.
doc: docs/dev/reference/setup-steps.md#the-memory-rule

Usage: count(cpus, available_bytes, per_worker_bytes) -> workers (at least 1)
"""

from __future__ import annotations

MIB = 1 << 20
RESERVE = 1536 * MIB
EXTRACT_WORKER = 560 * MIB      # measured peak working set 527.5 MiB (2026-12-11, setup-steps.md#the-memory-rule)
TRANSLATE_WORKER = 320 * MIB    # measured peak working set 297.1 MiB (2026-12-11, setup-steps.md#the-memory-rule)


# doc: docs/dev/reference/setup-steps.md#the-memory-rule
def count(cpus: int, available: int | None, per_worker: int, reserve: int = RESERVE) -> int:
    """min(cpus, (available - reserve) / per_worker), at least 1; cpus alone when free memory is unknown."""
    if available is None:
        return max(1, cpus)
    return max(1, min(cpus, (available - reserve) // per_worker))
