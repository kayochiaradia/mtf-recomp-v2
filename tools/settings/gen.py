"""Makes everything the settings table gives, or checks it is up to date: the runtime's C table, the player's settings
page, the launcher's settings and its table of languages, and the strings of every row in every menu language.

Why: runtime/core/base/cfg_table.toml is the one source of the runtime's options and of the menu's rows (AGENTS.md:
one declarative table). What is made from it is committed, and the gate runs this script with --check, so an edit of
the table that was not generated, a row without its texts, or a capability the runtime does not declare fails the
gate (decision 0013).

How:
  uv run python tools/settings/gen.py           writes runtime/core/base/cfg_table.c, docs/user/settings.md,
                                                recomplauncher.json (its config, groups and settings; other keys kept)
                                                and launcher/core/src/languages.rs
  uv run python tools/settings/gen.py --check   writes nothing: fails when any of them differs from what the table
                                                gives, or the strings check fails
The languages are the rows of assets/strings/languages.tsv (menu_languages.py checks the list). The strings check:
every text key the table names is in each assets/strings/<language>.json with a text that is not empty; the files
have the same keys (tools/settings/strings_todo.py lists what a file lacks); a key no row names starts with "ui."
(the menu's own texts) or "launcher." (the launcher's, launcher/); the language names (language.*) are the same in
every file and the list's; {placeholders} match. The capability and list names must be cfg_hooks.h's enums, in order.

doc: docs/dev/reference/settings.md#the-generator
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

# The two modules beside this script, found through its folder for the imports only: left on sys.path, the folder would
# shadow other modules named gen in a process that loads this one (the unit tests' worker processes import
# recomp/gen.py by that name).
_HERE = str(Path(__file__).resolve().parent)
sys.path.insert(0, _HERE)
try:
    import launcher_rows  # noqa: E402
    import menu_languages as languages  # noqa: E402
    import settings_emit as emit  # noqa: E402
    import settings_table as table  # noqa: E402
finally:
    sys.path.remove(_HERE)

ROOT = Path(__file__).resolve().parents[2]
SOURCE = "runtime/core/base/cfg_table.toml"
HOOKS = "runtime/core/base/cfg_hooks.h"
C_OUT = "runtime/core/base/cfg_table.c"
USER_OUT = "docs/user/settings.md"
LAUNCHER_OUT = "recomplauncher.json"
PLACEHOLDER = re.compile(r"\{[a-z0-9_]+\}")
# Texts no row names: the menu's own (strings_c.py compiles them) and the launcher's (launcher/core/src/texts.rs)
OWN_TEXTS = ("ui.", "launcher.")


def check_strings(t: table.Table, strings: dict[str, dict[str, str]],
                  listed: frozenset[str] = frozenset()) -> list[str]:
    """listed: the own names the language list adds (language.<code>), named whether or not a row shows them."""
    errors: list[str] = []
    keys = table.text_keys(t)
    for lang, texts in strings.items():
        for k, where in keys.items():
            if not isinstance(texts.get(k), str) or not texts[k].strip():
                errors.append(f"{lang}.json: no text for {k} ({where})")
        for k in texts:
            if k not in keys and k not in listed and not k.startswith(OWN_TEXTS):
                errors.append(f"{lang}.json: {k} is named by no row (a text of the menu's own starts with 'ui.', "
                              "of the launcher's with 'launcher.')")
            elif k.startswith(OWN_TEXTS) and (not isinstance(texts[k], str) or not texts[k].strip()):
                errors.append(f"{lang}.json: {k} has no text")
    langs = list(strings)
    first = strings[langs[0]] if langs else {}
    for lang in langs[1:]:
        other = strings[lang]
        for k in sorted(set(first) ^ set(other)):
            errors.append(f"{k}: in {langs[0]}.json or {lang}.json only")
        for k in sorted(set(first) & set(other)):
            a, b = first[k], other[k]
            if not isinstance(a, str) or not isinstance(b, str):
                continue
            if sorted(PLACEHOLDER.findall(a)) != sorted(PLACEHOLDER.findall(b)):
                errors.append(f"{k}: the placeholders differ between {langs[0]}.json and {lang}.json")
            if k.startswith("language.") and a != b:
                errors.append(f"{k}: a language's own name is the same in every file ({a!r}, {b!r})")
    return errors


def check_hooks(t: table.Table, header: str) -> list[str]:
    errors = []
    for kind, prefix, names in (("capability", "CFG_CAP_", t.capabilities), ("list", "CFG_LIST_", t.lists)):
        want = table.hooks_names(header, prefix)
        if want != names:
            errors.append(f"the table's {kind} names {names} are not cfg_hooks.h's {prefix}* enum {want} (same order)")
    return errors


def outputs(root: Path) -> tuple[dict[str, str], list[str]]:
    """What the table gives, by path, and every problem found (an empty dict when the table cannot be read)."""
    try:
        langs = languages.load(root)
        t = table.load((root / SOURCE).read_text(encoding="utf-8"), [x.code for x in langs])
        strings = languages.with_names(languages.catalogues(root, langs), langs)
    except (table.TableError, languages.LanguageError, OSError) as e:
        return {}, [str(e)]
    listed = frozenset(x.key for x in langs)
    errors = check_strings(t, strings, listed) + check_hooks(t, (root / HOOKS).read_text(encoding="utf-8"))
    if errors:
        return {}, errors
    en = strings["en"]
    launcher_path = root / LAUNCHER_OUT
    existing = json.loads(launcher_path.read_text(encoding="utf-8")) if launcher_path.exists() else None
    return {
        C_OUT: emit.c_source(t),
        USER_OUT: emit.user_page(t, en),
        LAUNCHER_OUT: emit.launcher_text(emit.launcher(t, en, existing)),
        languages.RUST_OUT: languages.rust_source(langs),
        launcher_rows.OUT: launcher_rows.rust_source(t),
    }, []


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--check", action="store_true", help="write nothing; fail when an output is not up to date")
    ap.add_argument("--root", type=Path, default=ROOT, help="the repository (the tests give a made-up one)")
    args = ap.parse_args(argv)
    made, errors = outputs(args.root)
    for e in errors:
        print(f"error: {e}")
    stale = []
    for rel, text in made.items():
        path = args.root / rel
        old = path.read_text(encoding="utf-8") if path.exists() else None
        if old == text:
            continue
        if args.check:
            stale.append(rel)
            print(f"error: {rel} is not what {SOURCE} gives: run uv run python tools/settings/gen.py")
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8", newline="\n")
            print(f"wrote {rel}")
    ok = not errors and not stale
    print(f"-- settings: {'ok' if ok else 'FAILED'}")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
