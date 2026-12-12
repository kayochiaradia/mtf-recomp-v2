"""Which steps a run runs: each step's key, compared with the state file's, and the steps that must run again
because a later one needs outputs that are gone.

Why: a step's key is a hash of everything its result depends on (its code, its options, the copy, the kit, and its
inputs' keys), so a key can be computed before anything runs and a plan is exact: the plan event names every step
that will run, and the overall progress is weighted by them alone. Pure (no process, no file written): tested
with made-up steps.
doc: docs/dev/reference/setup-steps.md#keys-and-resume

Usage: planned = make(steps, ctx, records, force={...}, start=None); needed_space(planned)
"""

from __future__ import annotations

import hashlib
import json
from dataclasses import dataclass
from functools import lru_cache
from pathlib import Path

from tools.setup.step import Context, Step, sources_of


@dataclass
class Planned:
    step: Step
    key: str
    run: bool
    why: str


@lru_cache(maxsize=None)
def file_hash(path: str, size: int, mtime_ns: int) -> str:
    """A file's SHA-256, cached by its path, size and date (a run hashes each code file once)."""
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while buf := f.read(1 << 20):
            h.update(buf)
    return h.hexdigest()


def hash_files(paths: list[Path]) -> str:
    h = hashlib.sha256()
    for p in paths:
        try:
            st = p.stat()
            h.update(f"{p.name}\0{file_hash(str(p), st.st_size, st.st_mtime_ns)}\0".encode())
        except OSError:
            h.update(f"{p.name}\0missing\0".encode())
    return h.hexdigest()


def key_of(step: Step, ctx: Context, input_keys: dict[str, str]) -> str:
    parts = {"id": step.id, "version": step.version, "sources": hash_files(sources_of(step)),
             "extra": step.key_extra(ctx), "inputs": {d: input_keys[d] for d in step.inputs}}  # fmt: skip
    return hashlib.sha256(json.dumps(parts, sort_keys=True, default=str).encode()).hexdigest()


# doc: docs/dev/reference/setup-steps.md#keys-and-resume
def make(steps: list[Step], ctx: Context, records: dict, force: set[str] | None = None,
         start: str | None = None) -> list[Planned]:  # fmt: skip
    """The plan. force: ids to run again whatever their keys, with every step that reads their outputs; start: run
    this step and every one after it."""
    force = set(force or ())
    ids = [s.id for s in steps]
    if start:
        force |= set(ids[ids.index(start):])
    keys: dict[str, str] = {}
    out: list[Planned] = []
    for s in steps:
        keys[s.id] = key_of(s, ctx, keys)
        rec = records.get(s.id)
        if not s.enabled(ctx):
            why, run = "not requested", False
        elif s.optional and any(p.run for p in out):
            why, run = "check after game preparation", True
        elif s.always:
            why, run = "runs whenever another step runs", False
        elif s.id in force:
            why, run = "asked for (--force or --from)", True
        elif rec is None or (s.optional and not isinstance(rec, dict)):
            why, run = "not run yet", True
        elif rec.get("key") != keys[s.id]:
            why, run = "its inputs, options or code changed", True
        elif not s.transient and not s.present(ctx, rec.get("record", {})):
            why, run = "its outputs are missing", True
        else:
            why, run = "current", False
        out.append(Planned(s, keys[s.id], run, why))
    by_id = {p.step.id: p for p in out}
    # A step forced or without a record (never run, or stopped while running) may leave other outputs than the ones
    # its readers were made from (a program linked again must be put in place again): what reads them runs again.
    again = {p.step.id for p in out if p.run and (p.step.id in force or p.step.id not in records)}
    for p in out:
        hit = [d for d in p.step.inputs if d in again]
        if hit:
            again.add(p.step.id)
            if not p.run:
                p.run, p.why = True, f"it reads the outputs of {hit[0]}, which runs again"
    for p in reversed(out):   # inputs come before the steps that read them: one pass reaches every chain
        if not p.run:
            continue
        for d in (*p.step.inputs, *p.step.needs):
            q = by_id[d]
            rec = records.get(d, {}).get("record", {})
            if q.step.transient and not q.run and not q.step.present(ctx, rec):
                q.run, q.why = True, f"{p.step.id} reads its outputs, which were removed"
    if any(p.run and not p.step.optional for p in out):
        for p in out:
            if p.step.always:
                p.run = True
    return out


# doc: docs/dev/reference/setup-steps.md#a-step
def needed_space(planned: list[Planned]) -> int:
    """The free bytes the steps to run need: the most, over them, of what the earlier ones left plus its peak."""
    level, most = 0, 0
    for p in planned:
        if p.run:
            most = max(most, level + p.step.peak)
            level += p.step.space
    return most
