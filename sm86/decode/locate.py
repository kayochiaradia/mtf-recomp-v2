"""Find the SM86 encoding specification on the developer's machine: `--spec`, else `MTF_SM86_SPEC`, else the path
named in `build/sm86/spec-path.txt`.

Why: this project never builds, downloads or ships a specification (docs/decisions/0010-sm86-encoding-spec.md); a
developer who already has one points at it, and every check that needs one finds it here or says how to point at it.
The pointer file keeps the specification where it is: nothing is copied into the project folder.

`load_encoding` picks the decoding model: that specification or the project's own table (sm86/table/, written from
published sources: decision 0010's follow-up), by `MTF_SM86_ENCODING` = auto | spec | own.
"""

from __future__ import annotations

import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
POINTER = ROOT / "build" / "sm86" / "spec-path.txt"
ENV = "MTF_SM86_SPEC"
HOW = (f"no SM86 encoding specification: pass --spec PATH, set {ENV}, or write the path of an instructions.json "
       f"already on this machine into {POINTER.relative_to(ROOT).as_posix()} "
       "(docs/decisions/0010-sm86-encoding-spec.md)")


class SpecMissing(Exception):
    """No specification was found; the message says how to point at one."""


def find(explicit: str | Path | None = None) -> Path | None:
    """The specification's path, or None when none is configured or the configured one does not exist."""
    if explicit:
        candidates = [Path(explicit)]
    else:
        candidates = []
        if os.environ.get(ENV):
            candidates.append(Path(os.environ[ENV]))
        if POINTER.is_file():
            line = POINTER.read_text(encoding="utf-8").strip()
            if line:
                candidates.append(Path(line))
    return next((p for p in candidates if p.is_file()), None)


def require(explicit: str | Path | None = None) -> Path:
    """The specification's path; SpecMissing (saying how to point at one) when there is none."""
    path = find(explicit)
    if path is None:
        where = f" ({explicit} does not exist)" if explicit else ""
        raise SpecMissing(HOW + where)
    return path


# doc: docs/dev/reference/sm86-table.md#choosing-the-source
ENCODING_ENV = "MTF_SM86_ENCODING"
CHOICES = ("auto", "spec", "own")


def load_encoding(choice: str | None = None, explicit_spec: str | Path | None = None):
    """The decoding model the decoder reads (EncodingSpec or the project's own table, OwnTable: one interface).

    choice (else MTF_SM86_ENCODING, else "auto"): "spec" the developer's specification (SpecMissing saying how to point
    at one when there is none), "own" the table in sm86/table/, "auto" the specification when one is found, else the
    own table. A specification in use is read exactly as before: the choice only picks which file is loaded."""
    from .spec import EncodingSpec
    from .table import OwnTable

    choice = (choice or os.environ.get(ENCODING_ENV) or "auto").strip().lower()
    if choice not in CHOICES:
        raise ValueError(
            f"{ENCODING_ENV}={choice!r}: use one of {', '.join(CHOICES)} (auto: the specification when "
            "one is found, else the project's own table in sm86/table/)"
        )
    if choice == "own":
        return OwnTable()
    path = require(explicit_spec) if choice == "spec" or explicit_spec else find()
    return EncodingSpec(path) if path is not None else OwnTable()


def is_own(model) -> bool:
    """Whether `model` (from load_encoding) is the project's own table rather than a specification."""
    return type(model).__name__ == "OwnTable"


def describe_encoding(model) -> str:
    """One line naming the model in use, for logs and reports."""
    meta = getattr(model, "meta", {}) or {}
    if is_own(model):
        return f"own table {Path(model.path).as_posix()} (version {meta.get('version', '?')})"
    return f"specification {Path(model.path).as_posix()}"
