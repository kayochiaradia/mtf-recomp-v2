"""The preparation's state file, <data>/game/setup-state.json: each finished step's key and record, and the copy.

Why: a run killed at any point resumes at the first step whose key or outputs are not current; that needs the keys
of the steps that finished, written as each one finishes and never half-written (a temporary file renamed over the
old one). A file that cannot be read is set aside and the run starts over (warning state-reset).
doc: docs/dev/reference/setup-steps.md#keys-and-resume

Usage: state, reset = load(path); state["steps"][id] = {...}; save(path, state)
"""

from __future__ import annotations

import json
import os
import tempfile
from pathlib import Path

FORMAT = 1


def empty() -> dict:
    return {"format": FORMAT, "copy": {}, "steps": {}}


def load(path: Path) -> tuple[dict, str]:
    """(the state, why it was reset or ""). A missing file is a first run, not a reset."""
    if not path.is_file():
        return empty(), ""
    try:
        d = json.loads(path.read_text(encoding="utf-8"))
        if not isinstance(d, dict) or d.get("format") != FORMAT or not isinstance(d.get("steps"), dict):
            raise ValueError(f"format {d.get('format') if isinstance(d, dict) else '?'}, this runner reads {FORMAT}")
        d.setdefault("copy", {})
        if not isinstance(d["copy"], dict) or not isinstance(d["copy"].get("path", ""), str):
            raise ValueError("its copy is not one this runner wrote")
        for name, rec in d["steps"].items():
            if not isinstance(rec, dict) or not isinstance(rec.get("key"), str) or not isinstance(
                    rec.get("record"), dict):  # fmt: skip
                raise ValueError(f"its record of the step {name} is not one this runner wrote")
        return d, ""
    except (OSError, ValueError) as e:
        return empty(), f"{path} cannot be read ({e})"


# doc: docs/dev/reference/setup-steps.md#security-review
def write_atomic(path: Path, text: str) -> None:
    """text into path through a temporary file renamed over it: a reader sees the old file or the new one."""
    path.parent.mkdir(parents=True, exist_ok=True)
    # Exclusive creation also prevents a stale symlink or hard link from redirecting a state write.
    fd, name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=path.parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.replace(name, path)
    finally:
        Path(name).unlink(missing_ok=True)


def save(path: Path, state: dict) -> None:
    write_atomic(path, json.dumps(state, indent=1, ensure_ascii=False) + "\n")
