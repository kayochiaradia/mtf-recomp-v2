"""Writes the menu's texts as a C header: the languages of assets/strings/languages.tsv (code, preferred font, the
console languages `auto` picks each for) and every key of their files but the launcher's own, sorted, with its texts.

Why: the in-game menu (runtime/ui/ui_strings.c) shows the same texts as docs/user/settings.md and the launcher, from
the one place they are written. They are compiled into the executable, so an installed game needs no strings folder.
tools/build/build.py runs this before compiling, into build/gen-ui/ui_strings_data.h (nothing of it is versioned);
gen.py --check (gate step 14) has already made sure every file holds the same keys. The launcher's own texts
(launcher.*) are left out: the menu never shows them, and the launcher embeds the files itself
(launcher/core/src/texts.rs).

Usage: uv run python tools/settings/strings_c.py [--out build/gen-ui]
doc: docs/dev/reference/ui.md#texts
"""

from __future__ import annotations

import argparse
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
OUT_NAME = "ui_strings_data.h"
LAUNCHER_OWN = "launcher."   # gen.py's OWN_TEXTS: the launcher's texts, not compiled into the menu


def c_string(s: str) -> str:
    """A C string literal of s in UTF-8, every byte outside printable ASCII escaped (no trigraph or hex run-on)."""
    out = []
    for b in s.encode("utf-8"):
        c = chr(b)
        if c in '"\\':
            out.append("\\" + c)
        elif 32 <= b < 127 and c != "?":
            out.append(c)
        else:
            out.append(f"\\{b:03o}")
    return '"' + "".join(out) + '"'


def header(strings: dict[str, dict[str, str]], langs: list[languages.Language]) -> str:
    """strings: each language's texts (its own names added: menu_languages.with_names), in the list's order."""
    keys = sorted(k for k in set().union(*(set(t) for t in strings.values())) if not k.startswith(LAUNCHER_OWN))
    console = [(c, i) for i, lang in enumerate(langs) for c in lang.console]
    codes = ", ".join(c_string(x.code) for x in langs)
    faces = ", ".join(f"UI_FACE_{x.face.upper()}" for x in langs)
    lines = ["// The menu's texts, written by tools/settings/strings_c.py from assets/strings: do not edit.",
             "#pragma once", f"#define UI_NLANGS {len(langs)}", f"#define UI_NKEYS {len(keys)}",
             f"#define UI_NCONSOLE {len(console)}",
             f"static const char *const UI_LANG_CODES[UI_NLANGS] = {{{codes}}};",
             "// the text font each language looks in first (ui_font.h)",
             f"static const UiFace UI_LANG_FACES[UI_NLANGS] = {{{faces}}};",
             "// the console's language codes menu-language = auto follows, with the language each picks",
             "static const UiConsoleLanguage UI_CONSOLE[UI_NCONSOLE] = {",
             *(f"    {{{c_string(c)}, {i}}}," for c, i in console), "};",
             "static const char *const UI_KEYS[UI_NKEYS] = {"]
    lines += [f"    {c_string(k)}," for k in keys]
    lines.append("};")
    lines.append("static const char *const UI_TEXTS[UI_NLANGS][UI_NKEYS] = {")
    for lang in (x.code for x in langs):
        lines.append("    {")
        lines += [f"        {c_string(strings[lang].get(k, strings['en'].get(k, k)))}," for k in keys]
        lines.append("    },")
    lines.append("};")
    return "\n".join(lines) + "\n"


def write(out: Path) -> Path:
    """The header into out (rewritten only when its text changes, so the build's dependency check stays quiet)."""
    langs = languages.load(ROOT)
    text = header(languages.with_names(languages.catalogues(ROOT, langs), langs), langs)
    out.mkdir(parents=True, exist_ok=True)
    p = out / OUT_NAME
    if not p.is_file() or p.read_text(encoding="utf-8") != text:
        p.write_text(text, encoding="utf-8")
    return p


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "gen-ui")
    print(f"strings_c: wrote {write(ap.parse_args().out)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
