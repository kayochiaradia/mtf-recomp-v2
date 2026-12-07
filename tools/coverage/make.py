"""Generate docs/coverage.tsv: one row per name the game imports, with the state of its replacement.

Why: the fidelity rule (notes/plano-1, section 2) says every function the game uses works like on the console, so
each of the imported names needs a row saying how: `lifted` (the SDK's own code, translated), `host` (replaced on the
host, same observable behaviour), `kernel` (reaches an SVC the runtime's kernel implements) or `service` (reaches a
system service the host implements). There is no "stub" state. tools/gate.py fails when a name has no row or a row
claims a state without naming where it is done and tested. The symbol names are linkage facts, safe to commit.

Input: build/survey/imports.tsv from tools/survey/imports.py (columns: module, namespace, "module" if a game module
defines it, "host" if mkw-recomp's runtime names it, mangled symbol). The "host" column is a hint about another
project's runtime, not a state of ours, so it is ignored here.

Merging: re-running keeps the state, where, test and note a person already wrote (matched by kind and symbol), adds new
symbols as `todo`, drops `import` rows whose symbol left the survey, and prints what was added and removed. Rows of
another `kind` (nvn, svc, ipc) come from other surveys and are kept untouched, so they are never wiped here. An `ipc`
row is a service command the host answers ("<interface>#<command id>", the service's port name as its namespace).
The namespace is always refreshed from the survey. The `kind` column says which survey a row belongs to.

Run: uv run python tools/coverage/make.py [--survey build/survey/imports.tsv] [--out docs/coverage.tsv]
"""

from __future__ import annotations

import argparse
import csv
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
COLUMNS = ["symbol", "kind", "namespace", "state", "where", "test", "note"]
OLD_COLUMNS = ["symbol", "namespace", "state", "where", "test", "note"]  # phase 0 tables: every row is an import
KINDS = ("import", "nvn", "svc", "ipc")  # which survey a row comes from; this script owns only "import"
STATES = ("todo", "lifted", "host", "kernel", "service")


def read_survey(path: Path) -> dict[str, str]:
    """symbol -> namespace, from imports.tsv. A repeated symbol keeps its first namespace."""
    out: dict[str, str] = {}
    with path.open(encoding="utf-8", newline="") as f:
        for n, row in enumerate(csv.reader(f, delimiter="\t", quoting=csv.QUOTE_NONE), 1):
            if not row:
                continue
            if len(row) != 5 or not row[4]:
                raise SystemExit(f"{path}:{n}: expected 5 tab-separated columns with a symbol, got {len(row)}")
            out.setdefault(row[4], row[1])
    return out


def read_coverage(path: Path) -> dict[tuple[str, str], dict[str, str]]:
    """(kind, symbol) -> row of an existing coverage table ({} when there is none yet). A phase 0 table without the
    `kind` column is read with every row as an import."""
    if not path.exists():
        return {}
    with path.open(encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f, delimiter="\t")
        if reader.fieldnames not in (COLUMNS, OLD_COLUMNS):
            raise SystemExit(f"{path}: header is {reader.fieldnames}, expected {COLUMNS}")
        rows = {}
        for r in reader:
            row = {c: r.get(c) or "" for c in COLUMNS}
            row["kind"] = row["kind"] or "import"
            rows[(row["kind"], row["symbol"])] = row
        return rows

def merge(
    survey: dict[str, str], old: dict[tuple[str, str], dict[str, str]]
) -> tuple[list[dict[str, str]], list[str], list[str]]:
    """(all rows sorted by kind, namespace, symbol; added symbols; removed symbols). Only rows of kind `import` follow
    the survey (added as todo, dropped when they left it); rows of other kinds (nvn, svc) pass through untouched, so
    their own surveys can share the table."""
    rows = []
    for symbol, ns in survey.items():
        base = {"symbol": symbol, "kind": "import", "state": "todo", "where": "", "test": "", "note": ""}
        row = dict(old.get(("import", symbol)) or base)
        row["namespace"] = ns
        rows.append(row)
    rows.extend(dict(r) for (kind, _), r in old.items() if kind != "import")
    rows.sort(key=lambda r: (KINDS.index(r["kind"]) if r["kind"] in KINDS else len(KINDS), r["namespace"], r["symbol"]))
    added = sorted(s for s in survey if ("import", s) not in old)
    removed = sorted(s for k, s in old if k == "import" and s not in survey)
    return rows, added, removed

def write_coverage(path: Path, rows: list[dict[str, str]]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    # LF line ends (.gitattributes) so the table diffs the same on every platform.
    with path.open("w", encoding="utf-8", newline="") as f:
        w = csv.DictWriter(f, fieldnames=COLUMNS, delimiter="\t", lineterminator="\n")
        w.writeheader()
        w.writerows(rows)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--survey", type=Path, default=ROOT / "build" / "survey" / "imports.tsv")
    ap.add_argument("--out", type=Path, default=ROOT / "docs" / "coverage.tsv")
    args = ap.parse_args(argv)
    if not args.survey.exists():
        print(f"make: {args.survey} not found; run tools/survey/imports.py first", file=sys.stderr)
        return 1
    survey = read_survey(args.survey)
    rows, added, removed = merge(survey, read_coverage(args.out))
    write_coverage(args.out, rows)
    print(f"{args.out}: {len(rows)} rows, {len(added)} added, {len(removed)} removed")
    for label, names in (("added", added), ("removed", removed)):
        for s in names[:20]:
            print(f"  {label}: {s}")
        if len(names) > 20:
            print(f"  ... and {len(names) - 20} more {label}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
