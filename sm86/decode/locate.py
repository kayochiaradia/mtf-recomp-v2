"""Which decoding model the SM86 tools read: the project's own table (sm86/table/), always, unless a developer asks for
the encoding specification on his machine (`--spec`, else `MTF_SM86_SPEC`, else the path named in
`build/sm86/spec-path.txt`).

Why: this project never builds, downloads or ships a specification (docs/decisions/0010-sm86-encoding-spec.md); since
the owner's decision of 2026-12-07 (its third follow-up) every tool decodes with the own table, and a specification is
only the checker's (tools/sm86table/compare.py) or a developer's explicit request. The pointer file keeps the
specification where it is: nothing is copied into the project folder.

`load_encoding` picks the model by `MTF_SM86_ENCODING` = own (the default) | spec.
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
CHOICES = ("own", "spec")


def resolve_choice(choice: str | None = None, explicit_spec: str | Path | None = None) -> str:
    """"own" or "spec": `choice`, else "spec" when a specification is passed explicitly (--spec PATH), else
    MTF_SM86_ENCODING, else "own". Another value (a leftover "auto" too) is a ValueError naming the two choices."""
    choice = (choice or ("spec" if explicit_spec else "") or os.environ.get(ENCODING_ENV) or "own").strip().lower()
    if choice not in CHOICES:
        raise ValueError(
            f"{ENCODING_ENV}={choice!r}: use own (the default: the project's table in sm86/table/) or spec (the "
            "developer's specification, for the checker: docs/decisions/0010-sm86-encoding-spec.md)"
        )
    return choice


def load_encoding(choice: str | None = None, explicit_spec: str | Path | None = None):
    """The decoding model the decoder reads (OwnTable, or EncodingSpec: one interface), as `resolve_choice` picks it.

    "own" the table in sm86/table/; "spec" the developer's specification (SpecMissing saying how to point at one when
    there is none), read exactly as before."""
    if resolve_choice(choice, explicit_spec) == "own":
        from .table import OwnTable

        return OwnTable()
    from .spec import EncodingSpec

    return EncodingSpec(require(explicit_spec))


def output_suffix(model) -> str:
    """What a tool appends to the names of the tables and folders it writes: "" for the own table (the outputs the
    runtime and the gate read), "-spec" for a specification, so a checker's run never overwrites them."""
    return "" if is_own(model) else "-spec"


def is_own(model) -> bool:
    """Whether `model` (from load_encoding) is the project's own table rather than a specification."""
    return type(model).__name__ == "OwnTable"


def describe_encoding(model) -> str:
    """One line naming the model in use, for logs and reports."""
    meta = getattr(model, "meta", {}) or {}
    if is_own(model):
        return f"own table {Path(model.path).as_posix()} (version {meta.get('version', '?')})"
    return f"specification {Path(model.path).as_posix()}"
