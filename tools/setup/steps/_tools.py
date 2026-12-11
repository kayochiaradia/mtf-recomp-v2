"""What several steps share: importing the project's tools as their own scripts import each other, the identity of
the kit and of clang for keys, a file's identity for records, the prepared version, and removing a folder.

Why: the tools under tools/prepare and tools/build are scripts that put their own folder on the import path and
import their neighbours by name; a step imports them the same way, so their exception classes are the ones they
raise. A step runs in a process of its own, so two folders' modules of one name never meet.
doc: docs/dev/reference/setup-steps.md#a-step

Usage: extract = tool("tools/prepare", "extract"); kit_identity(ctx); file_id(path); remove(path)
"""

from __future__ import annotations

import importlib
import os
import shutil
import stat
import sys
from pathlib import Path
from types import ModuleType

from tools.setup.plan import hash_files
from tools.setup.step import Context
from tools.setup.toolbox import CODE_ROOT


def tool(folder: str, name: str) -> ModuleType:
    """A script of a tools folder, imported as its neighbours import it (its folder first on the import path)."""
    path = str(CODE_ROOT / folder)
    if path not in sys.path:
        sys.path.insert(0, path)
    return importlib.import_module(name)


def version_of(ctx: Context) -> str:
    """The game version the check step found (the generated C and the glue are made for it)."""
    return ctx.records.get("check", {}).get("record", {}).get("version", "")


def kit_identity(ctx: Context) -> str:
    """A hash of every file of the runtime kit: a new runtime links the game again."""
    root = Path(ctx.tools.get("kit") or ".")
    files = sorted(p for p in root.rglob("*") if p.is_file()) if ctx.tools.get("kit") else []
    return hash_files(files)


def clang_identity(ctx: Context) -> list:
    path = ctx.tools.get("clang") or ""
    return [path, *(file_id(Path(path)) or {}).values()] if path else []


def file_id(path: Path) -> dict | None:
    """A file's size and date, kept in a record so a later run can tell it is the same file (a rename keeps both)."""
    try:
        st = path.stat()
    except OSError:
        return None
    return {"size": st.st_size, "mtime_ns": st.st_mtime_ns}


def same_file(path: Path, recorded: dict | None) -> bool:
    return recorded is not None and file_id(path) == recorded


def remove(path: Path) -> None:
    """A folder or a file, gone; read-only files too (Windows refuses to delete them as they are)."""

    def writable_then_retry(func, p, _exc):
        os.chmod(p, stat.S_IWRITE)
        func(p)

    if path.is_dir():
        shutil.rmtree(path, onexc=writable_then_retry)
    else:
        path.unlink(missing_ok=True)
