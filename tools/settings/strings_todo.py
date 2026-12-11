"""Lists, for each language of assets/strings/languages.tsv (or the codes given), the keys of en.json its file lacks,
each with its English text, and the keys it has that en.json does not: the work of a translation pass after en.json
gained, renamed or dropped texts.

Why: gen.py --check (gate step 14) refuses a language file whose keys differ from en.json's; this says what to do about
it, with the missing texts as JSON lines that can be pasted into the file in en.json's order and translated in place.
A text whose English changed while its key stayed is not found here: `git log -p assets/strings/en.json` shows those.

Usage: uv run python tools/settings/strings_todo.py [CODE ...]
  exit 0 when every file named has en.json's keys, 1 when one lacks or has more, 2 when the list cannot be read.
doc: docs/dev/reference/settings.md#languages
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

# the list of languages beside this script, found through its folder for the import only (gen.py says why)
_HERE = str(Path(__file__).resolve().parent)
sys.path.insert(0, _HERE)
try:
    import menu_languages as languages  # noqa: E402
finally:
    sys.path.remove(_HERE)

ROOT = Path(__file__).resolve().parents[2]


def todo(strings: dict[str, dict[str, str]], codes: list[str]) -> tuple[list[str], int]:
    """The report's lines and how many files differ from en.json."""
    en = strings["en"]
    lines, differ = [], 0
    for code in codes:
        texts = strings[code]
        lacks = [k for k in en if k not in texts]
        extra = [k for k in texts if k not in en]
        if not lacks and not extra:
            lines.append(f"{code}: up to date ({len(texts)} texts)")
            continue
        differ += 1
        lines.append(f"{code}: {len(lacks)} to translate, {len(extra)} not in en.json")
        lines += [f"  {json.dumps(k, ensure_ascii=False)}: {json.dumps(en[k], ensure_ascii=False)}," for k in lacks]
        lines += [f"  remove {k}" for k in extra]
    return lines, differ


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("codes", nargs="*", help="the languages to list (default: every one but English)")
    ap.add_argument("--root", type=Path, default=ROOT, help="the repository (the tests give a made-up one)")
    args = ap.parse_args(argv)
    try:
        langs = languages.load(args.root)
        strings = languages.catalogues(args.root, langs)
    except (languages.LanguageError, OSError) as e:
        print(f"error: {e}")
        return 2
    codes = args.codes or [x.code for x in langs[1:]]
    if unknown := [c for c in codes if c not in strings]:
        print(f"error: {', '.join(unknown)}: not a language of {languages.LIST}")
        return 2
    lines, differ = todo(strings, codes)
    print("\n".join(lines))
    return 1 if differ else 0


if __name__ == "__main__":
    raise SystemExit(main())
