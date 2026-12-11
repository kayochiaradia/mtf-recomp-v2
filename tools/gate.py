"""The project gate: lint, unit tests, content check and coverage check in one command.

Why: each phase of the plan ends at this gate before the next starts (notes/plano-1, sections 2 and 4). It is the
single answer to "is the tree acceptable": ruff clean, tests pass, nothing of the game in git, and every name the
game imports has an honest row in docs/coverage.tsv.

Checks, in order (all run even when one fails, so one run shows every problem):
  1. `ruff check .`
  2. `python -m unittest discover -s tests`
  3. tools/git/check_content.py --all (every file of the git index: tracked + staged)
  4. coverage: every symbol of build/survey/imports.tsv (when that file exists) has a row of kind `import` in
     docs/coverage.tsv; a row's kind is import/nvn/svc/ipc and its state one of todo/lifted/host/kernel/service; a state
     other than `todo` names `where` (repo paths separated by `;`, all existing) and, for `host` and `service`, a
     `test` path that exists. Rows of kind nvn/svc are checked the same way but not against the imports survey.
     `import` rows that are not in the survey only warn.
  5. docs: every `// doc:` / `# doc:` comment of the sources names a file under docs/ that exists and, after `#`,
     one of its headings (as a GitHub anchor: lower case, punctuation dropped, spaces as hyphens). (Phase 5a2) Every
     link between pages written as `name.md#anchor` in backticks (docs/, ARCHITECTURE.md, AGENTS.md, the READMEs)
     names a page, found from the linking page's folder, the repository root or docs/dev/reference/ (the reference
     pages, named bare across the docs), that has that heading.
  6. lifter (phase 2): a clang (tools/cpu/toolchain.py) and Unicorn must be present, so the differential tests of
     step 2 cannot have been skipped; then, for each supported version whose ExeFS is in build/game/<version>/exefs:
     tools/cpu/lift_coverage.py with no unhandled word allowed, recomp/gen.py into build/generated/<version>, and
     tools/cpu/compile_check.py (every chunk of main, 5% of sdk's, warning-free) in both CPU variants (avx2 =
     x86-64-v3, noavx2 = x86-64-v2). Without a game copy those three are skipped and say so. When the copy's NRO
     was captured (build/game/<version>/nro/capture.json, tools/build/nro_setup.py), the same three for it: its
     coverage with no unhandled word, its generation into the nro0 slot, and 5% of its chunks in the compile check.
     docs/dev/reference/nro-module.md#the-lifted-module-and-its-hash
  7. runtime (phase 3): tools/build/build.py --variant both --no-game, then each variant's self-tests
     (`mtf-recomp-selftest --selftest`, the runtime's own watchdog at 60 s and a 180 s bound on the process; they
     include the Vulkan back end's synthetic replay, skipped with the reason on a PC without a Vulkan device), then
     (phase 5c) that replay again under the Khronos validation layer (`--selftest=gfx-vk-replay --vk-validation 1`),
     which must report no error or warning, then (stage I1 of the installer) tools/build/link_check.py: a stand-in game
     linked by the link-only mode from a copy of the variant's runtime kit alone, in a folder whose path holds a space
     and a non-ASCII character, started in each situation of install-folders.md (none, installed, RecompLauncher's
     data folder, options over them, a data folder that cannot be made: exit 5); then the CPU check: the avx2 build
     told it runs on an x86-64-v2 CPU (MTF_TEST_CPU_LEVEL=2) must refuse with exit 4.
     docs/dev/reference/build.md#cpu-variants, docs/dev/reference/build.md#the-link-only-mode
  8. nvn (phase 5): tools/survey/nvn_names.py --check: runtime/gfx/nvn/nvn_names.inc is sorted, every procedure
     with a host function is kind H, and (with the driver survey under build/game/) the list and every kind are
     what the rules give. docs/dev/reference/nvn-objects.md#procedures
  9. shaders (phase 5a2): when build/shaders/ holds dumped shaders (`--shader-dump`), tools/gfx/shader_stats.py reads
     them all: each is whole (its control section, its key, its declared size) and has its pair. Skipped without a
     dump. docs/dev/reference/nvn-objects.md#known-problems
 10. overrides (phase 5a3): every SDK override of the runtime (the `{"symbol", fn, why, test}` rows of its OvrEntry
     tables, self-tests aside) names its symbol once, with a why and a test; an override of a name the game imports has
     the import's coverage row say so: `host` with the table's file in `where`, or `todo` with "trap" in the note (a
     trap that names itself, decision 0009). Overrides of SDK-internal names (no import) are counted.
     docs/dev/reference/movies.md#coverage
 11. sm86 (phase 5b): the Vulkan SDK's libshaderc and SPIRV-Tools must be found (sm86/spirv/sdk.py), so the
     translator tests of step 2 cannot have been skipped; then, when build/shaders/ holds dumped shaders,
     tools/shaders/translate_all.py --check with the project's own encoding table (no specification needed, decision
     0010): every dumped shader decodes, translates, compiles and validates for Vulkan 1.3 but the known gaps
     (KNOWN_GAPS, each with its reason and phase), and no structured program fails the flow check.
     docs/dev/reference/sm86-translator.md#failures
 12. sm86 table (decision 0010): the own table's own checks, none needing a specification:
     tools/sm86table/fetch_sources.py --check when build/reference/ holds the cited sources (their SHA-256 pins);
     with build/shaders-static/ (tools/shaders/extract.py), tools/sm86table/census.py (no word whose opcode has a
     class is refused, no bit outside a class's fields) and tools/sm86table/evidence.py (every claim a row rests on
     holds); and, when a developer's specification is on this machine, tools/sm86table/compare.py --glsl on the
     dumped shaders as the checker (no word differs where the translator reads, every program translates to the same
     GLSL or fails the same way with both). docs/dev/reference/sm86-table.md#how-to-test-it
 13. system surface: tools/survey/surface.py --check-host: docs/system-surface.tsv (every command the SDK can send
     on the services the game may open) has its shape, and its `name` and `host` columns are what this tree's
     command tables and coverage rows give, so a service written or removed shows there. It reads no game copy; the
     survey itself (the commands, the request shapes, what the game's imports lead to) is rerun by hand with one.
     docs/dev/reference/system-surface.md#how-to-regenerate
 14. settings: tools/settings/gen.py --check: runtime/core/base/cfg_table.c, docs/user/settings.md and
     recomplauncher.json's settings are what runtime/core/base/cfg_table.toml gives, every text a row names is in
     assets/strings/en.json and pt-BR.json, and the table's capabilities and lists are cfg_hooks.h's. (The runtime's
     own check that every row applying at once has its module's applier runs with the self-tests of step 7.)
     docs/dev/reference/settings.md#the-generator
 15. launcher (Rust): with the toolchain launcher/rust-toolchain.toml pins, found by tools/build/launcher_exe.py (a
     missing toolchain fails with how to install it), in launcher/: `cargo fmt --all --check`, `cargo clippy
     --workspace --all-targets --locked --offline -- -D warnings` and `cargo test --workspace --locked --offline` (the
     logic's tests and the program's own on made-up installations, with a stand-in child, never the game). Step 5
     checks the launcher's `doc:` comments too. docs/dev/reference/launcher.md#how-it-is-tested

Prints a count per state and exits non-zero on any failure. `--strict` also fails while any row is `todo`
(for later phases). Without the survey the coverage rows are still validated, but completeness is skipped.

Run: uv run python tools/gate.py [--strict] [--no-game]   (--no-game skips the steps of 6 that read the game copy)
Every step runs from the repository root; MTF_CLANG names the clang when none is on PATH or under build/toolchain/.
"""

from __future__ import annotations

import argparse
import csv
import importlib.util
import os
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
for _sub in ("tools/coverage", "tools/cpu", "tools/build", "recomp"):
    sys.path.insert(0, str(ROOT / _sub))
import launcher_exe  # noqa: E402  (paths set just above)
import layout  # noqa: E402
import make as coverage_make  # noqa: E402
import nro_setup  # noqa: E402
import toolchain  # noqa: E402
import versions  # noqa: E402

DOC_REF = re.compile(r"^\s*(?://[!/]?|#) doc: (\S+)\s*$")   # `//! doc:` and `/// doc:` too (the launcher's Rust)
SOURCE_GLOBS = ("recomp/*.py", "tools/**/*.py", "tests/*.py", "runtime/**/*.h", "runtime/**/*.c", "sm86/**/*.py",
                "launcher/**/*.rs", "launcher/**/Cargo.toml")
DOC_LINK = re.compile(r"`([\w./-]+\.md)#([\w-]+)`")
PAGE_GLOBS = ("docs/**/*.md", "ARCHITECTURE.md", "AGENTS.md", "README.md", "runtime/**/README.md",
              "tools/**/README.md", "recomp/**/README.md", "tests/README.md", "sm86/**/README.md", "launcher/README.md")

NEEDS_TEST = ("host", "service")
OVR_TABLE = re.compile(r"OvrEntry\s+\w+\[\]\s*=\s*\{(.*?)\n\};", re.S)
OVR_ROW = re.compile(r'\{\s*"([^"]+)"\s*,\s*(\w+)\s*,\s*([^,]*?)\s*,\s*([^}]*?)\s*\}', re.S)


def override_rows(root: Path) -> tuple[dict[str, list[str]], list[str]]:
    """(symbol -> the runtime files whose OvrEntry tables list it, rows with no why or test); self-tests aside."""
    found: dict[str, list[str]] = {}
    bad: list[str] = []
    for src in sorted(root.glob("runtime/**/*.c")):
        rel = src.relative_to(root).as_posix()
        if rel.startswith("runtime/tests/"):
            continue
        for table in OVR_TABLE.finditer(src.read_text(encoding="utf-8", errors="replace")):
            for sym, _fn, why, test in OVR_ROW.findall(table.group(1)):
                found.setdefault(sym, []).append(rel)
                if why in ("", "NULL", '""') or test in ("", "NULL", '""'):
                    bad.append(f"{rel}: the override of {sym} has no why or no test")
    return found, bad


def check_overrides(root: Path, survey: Path, table: Path) -> tuple[list[str], dict[str, int]]:
    """Step 10 of the module docstring: (errors, counts: overrides, of imported names, of SDK-internal names)."""
    found, errors = override_rows(root)
    imports = set(coverage_make.read_survey(survey)) if survey.exists() else None
    rows: dict[str, dict[str, str]] = {}
    if table.exists():
        with table.open(encoding="utf-8", newline="") as f:
            rows = {r["symbol"]: r for r in csv.DictReader(f, delimiter="\t") if r.get("kind") == "import"}
    counts = {"overrides": len(found), "imported": 0, "internal": 0}
    for sym, files in sorted(found.items()):
        if len(files) > 1:
            errors.append(f"{sym} is overridden {len(files)} times ({', '.join(files)})")
        imported = sym in imports if imports is not None else sym in rows
        if not imported:
            counts["internal"] += 1
            continue
        counts["imported"] += 1
        row = rows.get(sym)
        if row is None:
            errors.append(f"{sym}: overridden in {files[0]} but has no import row in {table.name}")
        elif row["state"] == "host":
            if files[0] not in [w.strip() for w in row["where"].split(";")]:
                errors.append(f"{sym}: its {table.name} row (host) does not name {files[0]} in `where`")
        elif not (row["state"] == "todo" and "trap" in row["note"]):
            errors.append(f"{sym}: overridden in {files[0]} but its {table.name} row says {row['state']}")
    return errors, counts


def repo_path_exists(root: Path, text: str) -> bool:
    """True when `text` is a relative path that stays inside `root` and exists (no absolute paths, no `..` escapes)."""
    p = Path(text)
    if not text or p.is_absolute() or p.drive:
        return False
    target = (root / p).resolve()
    return root.resolve() in target.parents and target.exists()


def check_coverage(
    root: Path, survey: Path, table: Path, *, strict: bool = False
) -> tuple[list[str], list[str], Counter]:
    """(errors, warnings, count per state). Paths in rows are relative to `root`."""
    errors: list[str] = []
    warnings: list[str] = []
    counts: Counter = Counter()
    if not table.exists():
        if survey.exists():
            errors.append(f"{table} is missing: run tools/coverage/make.py")
        return errors, warnings, counts
    with table.open(encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f, delimiter="\t")
        if reader.fieldnames != coverage_make.COLUMNS:
            return [f"{table}: header is {reader.fieldnames}, expected {coverage_make.COLUMNS}"], warnings, counts
        rows = list(reader)
    seen: set[tuple[str, str]] = set()
    for n, row in enumerate(rows, 2):  # line 1 is the header
        sym, state, kind = row["symbol"], row["state"], row["kind"]
        where = f"{table.name}:{n} {sym}"
        if kind not in coverage_make.KINDS:
            errors.append(f"{where}: kind '{kind}' is not one of {', '.join(coverage_make.KINDS)}")
            continue
        if (kind, sym) in seen:
            errors.append(f"{where}: duplicate row")
        seen.add((kind, sym))
        if state not in coverage_make.STATES:
            errors.append(f"{where}: state '{state}' is not one of {', '.join(coverage_make.STATES)}")
            continue
        counts[state] += 1
        if state == "todo":
            if strict:
                errors.append(f"{where}: still todo (--strict)")
            continue
        parts = [p.strip() for p in row["where"].split(";") if p.strip()]
        if not parts:
            errors.append(f"{where}: state {state} needs `where` (a repo path)")
        for p in parts:
            if not repo_path_exists(root, p):
                errors.append(f"{where}: where '{p}' is not an existing repo path")
        if state in NEEDS_TEST:
            if not row["test"].strip():
                errors.append(f"{where}: state {state} needs `test` (a repo path)")
            elif not repo_path_exists(root, row["test"].strip()):
                errors.append(f"{where}: test '{row['test']}' is not an existing repo path")
    if survey.exists():
        wanted = coverage_make.read_survey(survey)
        imported = {s for k, s in seen if k == "import"}  # nvn and svc rows have their own surveys
        missing = sorted(set(wanted) - imported)
        errors.extend(f"{table.name}: no row for imported symbol {s}" for s in missing[:20])
        if len(missing) > 20:
            errors.append(f"{table.name}: ... and {len(missing) - 20} more symbols without a row")
        extra = sorted(imported - set(wanted))
        if extra:
            warnings.append(f"{len(extra)} rows are not in the survey (e.g. {extra[0]})")
    else:
        warnings.append(f"{survey} not found: completeness of the table not checked")
    return errors, warnings, counts


def anchor(heading: str) -> str:
    """The GitHub anchor of a Markdown heading's text."""
    return re.sub(r"[^\w\- ]", "", heading.strip().lower()).replace(" ", "-")


def check_doc_refs(root: Path) -> tuple[list[str], int]:
    """(errors, references checked) for the `doc:` comments of the sources under root."""
    errors, count, anchors = [], 0, {}
    for pattern in SOURCE_GLOBS:
        for src in sorted(root.glob(pattern)):
            for n, line in enumerate(src.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                m = DOC_REF.match(line)
                if not m:
                    continue
                count += 1
                where = f"{src.relative_to(root).as_posix()}:{n}"
                path, _, frag = m.group(1).partition("#")
                if not path.startswith("docs/") or not repo_path_exists(root, path):
                    errors.append(f"{where}: doc reference {m.group(1)}: no such file under docs/")
                    continue
                if path not in anchors:
                    text = (root / path).read_text(encoding="utf-8")
                    anchors[path] = {anchor(h) for h in re.findall(r"^#{1,6} (.+)$", text, re.M)}
                if frag and frag not in anchors[path]:
                    errors.append(f"{where}: {path} has no heading with anchor #{frag}")
    return errors, count


def headings(page: Path, cache: dict[Path, set[str]]) -> set[str]:
    """The anchors of a page's headings, read once."""
    if page not in cache:
        cache[page] = {anchor(h) for h in re.findall(r"^#{1,6} (.+)$", page.read_text(encoding="utf-8"), re.M)}
    return cache[page]


def check_doc_links(root: Path) -> tuple[list[str], int]:
    """(errors, links checked) for the `page.md#anchor` links between the pages under root (step 5)."""
    errors, count, cache = [], 0, {}
    pages = sorted({p for pattern in PAGE_GLOBS for p in root.glob(pattern) if p.is_file()})
    for page in pages:
        for n, line in enumerate(page.read_text(encoding="utf-8").splitlines(), 1):
            for m in DOC_LINK.finditer(line):
                count += 1
                path, frag = m.groups()
                where = f"{page.relative_to(root).as_posix()}:{n}"
                found = next((c for c in (page.parent / path, root / path, root / "docs/dev/reference" / path)
                              if c.is_file() and root.resolve() in c.resolve().parents), None)  # fmt: skip
                if found is None:
                    errors.append(f"{where}: link {path}#{frag}: no such page")
                elif frag not in headings(found, cache):
                    errors.append(f"{where}: {found.relative_to(root).as_posix()} has no heading with anchor #{frag}")
    return errors, count


def shader_stage() -> bool:
    """Step 9 of the module docstring."""
    dump = ROOT / "build" / "shaders"
    if not dump.is_dir() or not any(dump.iterdir()):
        print("shaders: no dumped shaders in build/shaders (`--shader-dump`): skipped")
        return True
    return run("shaders", [sys.executable, "tools/gfx/shader_stats.py", str(dump)])


def sm86_stage() -> bool:
    """Step 11 of the module docstring."""
    sys.path.insert(0, str(ROOT))
    from sm86.spirv import sdk  # noqa: PLC0415  (the repository root is put on the path only here)
    from sm86.spirv.validate import Validator  # noqa: PLC0415

    try:
        sdk.library("shaderc"), Validator()  # the validator: the library, else the spirv-val program
    except sdk.SdkMissing as e:
        print(f"error: {e} (without it the translator tests were skipped)")
        return False
    dump = ROOT / "build" / "shaders"
    if not dump.is_dir() or not any(dump.glob("*.ctl")):
        print("sm86: no dumped shaders in build/shaders (`--shader-dump`): the translation check skipped")
        return True
    # the own table whatever MTF_SM86_ENCODING says: this is the player's path (decision 0010, follow-up 3)
    own = {**os.environ, "MTF_SM86_ENCODING": "own"}
    return run("sm86 translate", [sys.executable, "tools/shaders/translate_all.py", "--check"], env=own)


def sm86_table_stage() -> bool:
    """Step 12 of the module docstring."""
    sys.path.insert(0, str(ROOT))
    from sm86.decode import locate  # noqa: PLC0415  (the repository root is put on the path only here)

    py, ok = sys.executable, True
    if (ROOT / "build" / "reference").is_dir():
        ok &= run("sm86 table sources", [py, "tools/sm86table/fetch_sources.py", "--check"])
    else:
        print("sm86 table: build/reference/ not fetched (tools/sm86table/fetch_sources.py): the source pins skipped")
    static = ROOT / "build" / "shaders-static"
    if static.is_dir() and any(static.glob("*.ctl")):
        ok &= run("sm86 table census", [py, "tools/sm86table/census.py", "--shaders", str(static)])
        ok &= run("sm86 table evidence", [py, "tools/sm86table/evidence.py", "--shaders", str(static)])
    else:
        print("sm86 table: no build/shaders-static (tools/shaders/extract.py): the census and the evidence skipped")
    dump = ROOT / "build" / "shaders"
    if not dump.is_dir() or not any(dump.glob("*.ctl")):
        print("sm86 table: no dumped shaders in build/shaders (`--shader-dump`): the checker (compare.py) skipped")
        return ok
    if locate.find() is None:
        print(f"sm86 table: {locate.HOW}: the checker (compare.py) skipped")
    else:
        ok &= run("sm86 table checker", [py, "tools/sm86table/compare.py", "--shaders", str(dump), "--glsl"])
    return ok


def lifter_stage(no_game: bool) -> bool:
    """Step 6 of the module docstring."""
    ok = True
    clang = toolchain.find_clang()
    if not clang:
        print(f"error: {toolchain.NO_CLANG}")
        ok = False
    if importlib.util.find_spec("unicorn") is None:
        print("error: Unicorn is missing (the differential tests were skipped): uv sync --group dev")
        ok = False
    if no_game:
        print("lifter: --no-game: coverage, generation and compile check of the game's modules not run")
        return ok
    for v in versions.VERSIONS:
        exefs = ROOT / "build" / "game" / v.name / "exefs"
        if not exefs.is_dir():
            print(f"lifter: {v.name}: no game copy at {exefs.relative_to(ROOT).as_posix()}: coverage, generation and "
                  "compile check skipped (tools/prepare extracts it)")
            continue
        py, out = sys.executable, ROOT / "build" / "generated" / v.name
        ok &= run(f"lift_coverage {v.name}", [py, "tools/cpu/lift_coverage.py", "--exefs", str(exefs),
                                              "--max-unhandled", "0", "--list", "0"])
        ok &= run(f"generate {v.name}", [py, "recomp/gen.py", "--exefs", str(exefs), "--out", str(out)])
        share = "main=1,sdk=0.05"
        nro = nro_setup.captured(v.name)
        if nro:
            base = f"{next(e.base for e in layout.layout(exefs) if e.name == nro_setup.SLOT):#x}"
            ok &= run(f"lift_coverage {v.name} nro0", [py, "tools/cpu/lift_coverage.py", "--module", str(nro), "--base",
                                                       base, "--name", "nro0", "--max-unhandled", "0", "--list", "0"])
            ok &= run(f"generate {v.name} nro0", [py, "recomp/gen.py", "--module", str(nro), "--name", "nro0", "--out",
                                                  str(out)])  # fmt: skip
            share += ",nro0=0.05"
        else:
            print(f"lifter: {v.name}: no captured NRO (tools/build/build.py captures it): its steps skipped")
        if clang:
            ok &= run(f"compile check {v.name}", [py, "tools/cpu/compile_check.py", "--gen", str(out), "--variant",
                                                  "both", "--share", share])  # fmt: skip
    return ok


def runtime_stage() -> bool:
    """Step 7 of the module docstring."""
    if not toolchain.find_clang():
        print(f"error: {toolchain.NO_CLANG}")
        return False
    py = sys.executable
    if not run("build self-tests", [py, "tools/build/build.py", "--variant", "both", "--no-game"]):
        return False
    ok = True
    exe_name = "mtf-recomp-selftest" + (".exe" if os.name == "nt" else "")
    bins = {v: ROOT / "build" / "bin" / (v if os.name == "nt" else f"linux-{v}") / exe_name for v in ("avx2", "noavx2")}
    level = cpu_level()
    behind = ["--window-focus", "0"]   # a window never takes the keyboard (docs/dev/reference/window.md#the-focus)
    for v, exe in bins.items():
        if v == "avx2" and level < 3:
            print(f"selftest avx2: this PC is x86-64-v{level}: not run (the refusal is checked below)")
            continue
        ok &= run(f"selftest {v}", [str(exe), "--selftest", *behind, "--timeout", "60"], timeout=180)
        replay = [str(exe), "--selftest=gfx-vk-replay", "--vk-validation", "1", *behind, "--timeout", "60"]
        ok &= run(f"vk replay under validation {v}", replay, timeout=120)
        # the link-only mode from a copy of the variant's runtime kit, and the installation's folders (build.md)
        ok &= run(f"link check {v}", [py, "tools/build/link_check.py", "--variant", v], timeout=300)
    env = {**os.environ, "MTF_TEST_CPU_LEVEL": "2"}
    print(f"== cpu check: {bins['avx2']} --selftest with MTF_TEST_CPU_LEVEL=2", flush=True)
    try:
        r = subprocess.run([str(bins["avx2"]), "--selftest", *behind], cwd=ROOT, env=env, capture_output=True,
                           text=True, timeout=30, check=False)  # fmt: skip
        refused = r.returncode == 4 and "noavx2" in r.stderr
        detail = f"exit {r.returncode}: {r.stderr.strip().splitlines()[0] if r.stderr.strip() else '(no message)'}"
    except subprocess.TimeoutExpired:
        refused, detail = False, "did not exit within 30 s"
    print(f"-- cpu check: {'ok' if refused else 'FAILED'} ({detail})", flush=True)
    return ok and refused


def cpu_level() -> int:
    """This PC's x86-64 level, from the build's probe (tools/build/build.py)."""
    sys.path.insert(0, str(ROOT / "tools" / "build"))
    import build  # noqa: PLC0415  (tools/build is put on the path only here)

    try:
        return build.cpu_probe(toolchain.find_clang())
    except (OSError, subprocess.CalledProcessError, ValueError):
        return 3


def launcher_stage() -> bool:
    """Step 15 of the module docstring."""
    try:
        steps = launcher_exe.checks()
    except launcher_exe.LauncherError as e:
        print(f"error: {e}")
        return False
    ok = True
    for label, cmd, env in steps:   # in launcher/: its .cargo/config.toml puts the build under build/launcher
        ok &= run(label, cmd, env=env, cwd=launcher_exe.WORKSPACE)
    return ok


def run(label: str, cmd: list[str], timeout: float | None = None, env: dict[str, str] | None = None,
        cwd: Path = ROOT) -> bool:
    print(f"== {label}: {' '.join(cmd)}", flush=True)
    try:
        ok = subprocess.run(cmd, cwd=cwd, check=False, timeout=timeout, env=env).returncode == 0
    except subprocess.TimeoutExpired:   # subprocess.run kills the process before raising
        print(f"error: {label} did not end within {timeout} s (killed)")
        ok = False
    print(f"-- {label}: {'ok' if ok else 'FAILED'}", flush=True)
    return ok


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--strict", action="store_true", help="also fail while any coverage row is still `todo`")
    ap.add_argument("--no-game", action="store_true", help="skip the lifter steps that read the game copy")
    args = ap.parse_args(argv)
    py = sys.executable
    results = {
        "ruff": run("ruff", [py, "-m", "ruff", "check", "."]),
        "tests": run("tests", [py, "-m", "unittest", "discover", "-s", "tests"]),
        "content": run("content", [py, "tools/git/check_content.py", "--all"]),
    }
    print("== coverage", flush=True)
    errors, warnings, counts = check_coverage(
        ROOT,
        ROOT / "build" / "survey" / "imports.tsv",
        ROOT / "docs" / "coverage.tsv",
        strict=args.strict,
    )
    for w in warnings:
        print(f"warning: {w}")
    for e in errors:
        print(f"error: {e}")
    summary = ", ".join(f"{s}={counts.get(s, 0)}" for s in coverage_make.STATES)
    print(f"-- coverage: {sum(counts.values())} rows ({summary}): {'FAILED' if errors else 'ok'}")
    results["coverage"] = not errors
    print("== docs", flush=True)
    doc_errors, refs = check_doc_refs(ROOT)
    for e in doc_errors:
        print(f"error: {e}")
    link_errors, links = check_doc_links(ROOT)
    for e in link_errors:
        print(f"error: {e}")
    print(f"-- docs: {refs} doc references, {links} links between pages: "
          f"{'FAILED' if doc_errors or link_errors else 'ok'}")
    results["docs"] = not doc_errors and not link_errors
    print("== lifter", flush=True)
    results["lifter"] = lifter_stage(args.no_game)
    print(f"-- lifter: {'ok' if results['lifter'] else 'FAILED'}", flush=True)
    print("== runtime", flush=True)
    results["runtime"] = runtime_stage()
    print(f"-- runtime: {'ok' if results['runtime'] else 'FAILED'}", flush=True)
    results["nvn"] = run("nvn names", [py, "tools/survey/nvn_names.py", "--check"])
    results["shaders"] = shader_stage()
    print("== overrides", flush=True)
    ovr_errors, ovr = check_overrides(ROOT, ROOT / "build" / "survey" / "imports.tsv", ROOT / "docs" / "coverage.tsv")
    for e in ovr_errors:
        print(f"error: {e}")
    print(f"-- overrides: {ovr['overrides']} SDK overrides ({ovr['imported']} of names the game imports, "
          f"{ovr['internal']} SDK-internal): {'FAILED' if ovr_errors else 'ok'}")
    results["overrides"] = not ovr_errors
    print("== sm86", flush=True)
    results["sm86"] = sm86_stage()
    print(f"-- sm86: {'ok' if results['sm86'] else 'FAILED'}", flush=True)
    print("== sm86 table", flush=True)
    results["sm86 table"] = sm86_table_stage()
    print(f"-- sm86 table: {'ok' if results['sm86 table'] else 'FAILED'}", flush=True)
    results["system surface"] = run("system surface", [py, "tools/survey/surface.py", "--check-host"])
    results["settings"] = run("settings", [py, "tools/settings/gen.py", "--check"])
    print("== launcher", flush=True)
    results["launcher"] = launcher_stage()
    print(f"-- launcher: {'ok' if results['launcher'] else 'FAILED'}", flush=True)
    failed =[k for k, ok in results.items() if not ok]
    print(f"GATE {'FAILED: ' + ', '.join(failed) if failed else 'PASSED'}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
