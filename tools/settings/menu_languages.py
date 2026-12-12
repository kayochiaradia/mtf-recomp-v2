"""The menu's languages: assets/strings/languages.tsv read and checked, the language files it names read, each
language's own name put into every file's texts, and the launcher's language table written as Rust.

Why: the set of languages is data (one row per language), so the generator (the menu-language row's choices and the
players' page), the runtime (strings_c.py: the texts, the console languages that `auto` follows, the font a language
prefers) and the launcher (its table, below) all take it from one list. Adding a language is its file and its row.

The list's columns, one row per language in menu order, English first (the fallback of every missing text):
  code     the file's name, assets/strings/<code>.json, and the menu-language value (a BCP 47 tag)
  name     the language's own name, the same in every language (its choice in the menu: language.<code>)
  face     the text font of the menu it prefers (ui_font.h's UiFace): standard (Latin, Greek, Cyrillic, Japanese),
           sc (Chinese simplified), tc (Chinese traditional) or ko (Korean)
  console  the console's language codes (runtime/sdk/services/system_settings.c) whose menu-language = auto picks it
  desktop  other system language tags than its code the launcher picks it for (launcher/core/src/texts.rs choose:
           the tag, then the tag without its last subtags; `xx-*` stands for any tag of language xx with a subtag
           that no row names more closely)

Used by gen.py and strings_c.py; not run on its own.
doc: docs/dev/reference/settings.md#languages
"""

from __future__ import annotations

import csv
import json
import re
from dataclasses import dataclass
from pathlib import Path

LIST = "assets/strings/languages.tsv"
CONSOLE_SOURCE = "runtime/sdk/services/system_settings.c"
RUST_OUT = "launcher/core/src/languages.rs"
COLUMNS = ["code", "name", "face", "console", "desktop"]
# ui_font.h's UiFace a language may put first (UI_FACE_<NAME>); the Chinese simplified extension and the buttons are
# never a language's first font
FACES = ("standard", "sc", "tc", "ko")
CODE = re.compile(r"[a-z]{2,3}(-[A-Z][a-z]{3})?(-([A-Z]{2}|[0-9]{3}))?")
TAG = re.compile(r"[a-z]{2,3}(-([A-Z][a-z]{3}|[A-Z]{2}|[0-9]{3}|\*))*")


class LanguageError(ValueError):
    pass


@dataclass(frozen=True)
class Language:
    code: str
    name: str
    face: str
    console: tuple[str, ...]
    desktop: tuple[str, ...]

    @property
    def key(self) -> str:
        """The text key of its own name: the menu-language row's label for it."""
        return f"language.{self.code}"


def console_codes(root: Path) -> list[str]:
    """The console's language codes, in nn::settings::Language order (system_settings.c's CODES)."""
    text = (root / CONSOLE_SOURCE).read_text(encoding="utf-8")
    m = re.search(r"CODES\[SETTINGS_LANGUAGE_COUNT\]\s*=\s*\{(.*?)\};", text, re.S)
    if not m:
        raise LanguageError(f"{CONSOLE_SOURCE}: its CODES list was not found")
    return re.findall(r'"([^"]+)"', m.group(1))


def load(root: Path) -> list[Language]:
    """The languages of the list, checked against the files and the console's codes: raises LanguageError naming every
    problem."""
    folder = root / LIST
    errors: list[str] = []
    with folder.open(encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f, delimiter="\t")
        if reader.fieldnames != COLUMNS:
            raise LanguageError(f"{LIST}: the columns are {COLUMNS}, not {reader.fieldnames}")
        rows = list(reader)
    known = console_codes(root)
    out: list[Language] = []
    seen_console: dict[str, str] = {}
    seen_desktop: dict[str, str] = {}
    for n, row in enumerate(rows, 2):
        if None in row or any(v is None for v in row.values()):
            errors.append(f"{LIST}:{n}: not {len(COLUMNS)} columns separated by tabs")
            continue
        lang = Language(row["code"], row["name"].strip(), row["face"], tuple(row["console"].split()),
                        tuple(row["desktop"].split()))
        where = f"{LIST}:{n} ({lang.code})"
        if not CODE.fullmatch(lang.code) or any(x.code == lang.code for x in out):
            errors.append(f"{where}: the code is not a language tag (xx, xx-YY, xx-419, xx-Hant) or is listed twice")
        if not lang.name:
            errors.append(f"{where}: no own name")
        if lang.face not in FACES:
            errors.append(f"{where}: face {lang.face!r} is not one of {FACES}")
        for c in lang.console:
            if c not in known:
                errors.append(f"{where}: {c!r} is not a language code of the console ({CONSOLE_SOURCE})")
            elif c in seen_console:
                errors.append(f"{where}: the console's {c} already picks {seen_console[c]}")
            seen_console[c] = lang.code
        if lang.code.lower() in seen_desktop:
            errors.append(f"{where}: the desktop tag {lang.code} already picks {seen_desktop[lang.code.lower()]}")
        seen_desktop[lang.code.lower()] = lang.code
        for t in lang.desktop:
            if not TAG.fullmatch(t) or t.lower() == lang.code.lower():
                errors.append(f"{where}: desktop tag {t!r} is not a language tag, or is the code (which picks it)")
            elif t.lower() in seen_desktop:
                errors.append(f"{where}: the desktop tag {t} already picks {seen_desktop[t.lower()]}")
            seen_desktop[t.lower()] = lang.code
        if not (root / "assets/strings" / f"{lang.code}.json").is_file():
            errors.append(f"{where}: assets/strings/{lang.code}.json does not exist")
        out.append(lang)
    if not out or out[0].code != "en":
        errors.append(f"{LIST}: English (en) is the first language: the text of any key another file lacks")
    files = {p.stem for p in (root / "assets/strings").glob("*.json")}
    for stem in sorted(files - {x.code for x in out}):
        errors.append(f"assets/strings/{stem}.json: no row of {LIST} names it")
    if errors:
        raise LanguageError("\n".join(errors))
    return out


def catalogues(root: Path, languages: list[Language]) -> dict[str, dict[str, str]]:
    """Each language's file, key to text, in the list's order."""
    out = {}
    for lang in languages:
        name = f"assets/strings/{lang.code}.json"
        try:
            texts = json.loads((root / name).read_text(encoding="utf-8"))
        except json.JSONDecodeError as e:
            raise LanguageError(f"{name}: not JSON: {e}") from e
        if not isinstance(texts, dict) or not all(isinstance(v, str) for v in texts.values()):
            raise LanguageError(f"{name}: not one object of key and text")
        out[lang.code] = texts
    return out


def with_names(strings: dict[str, dict[str, str]], languages: list[Language]) -> dict[str, dict[str, str]]:
    """The texts with every language's own name under language.<code> (the list's, in every file); a file that has
    such a key already (the console-language row names some of them too) must have the list's name."""
    out = {}
    for code, texts in strings.items():
        out[code] = dict(texts)
        for lang in languages:
            if lang.key in texts and texts[lang.key] != lang.name:
                raise LanguageError(f"{code}.json: {lang.key} is {texts[lang.key]!r}, not the own name "
                                    f"{lang.name!r} of {LIST}")
            out[code][lang.key] = lang.name
    return out


def rust_source(languages: list[Language]) -> str:
    """launcher/core/src/languages.rs: the languages with their desktop tags and their files, embedded."""
    lines = ["//! The launcher's languages, English first: written by `tools/settings/gen.py` from",
             "//! `assets/strings/languages.tsv` (do not edit; `gen.py --check` fails when it differs).",
             "//! doc: docs/dev/reference/launcher.md#messages", "",
             "/// One language: its code, the system language tags that pick it ([`crate::texts::choose`]), its file.",
             "pub struct Language {", "    pub code: &'static str,", "    pub desktop: &'static [&'static str],",
             "    pub json: &'static str,", "}", "", "pub const LANGUAGES: &[Language] = &["]
    for lang in languages:
        fields = [f'code: "{lang.code}"', f"desktop: &[{', '.join(json.dumps(t) for t in lang.desktop)}]",
                  f'json: include_str!(concat!(env!("OUT_DIR"), "/{lang.code}.json"))']
        one = f"    Language {{ {', '.join(fields)} }},"
        # as cargo fmt writes it (launcher/rustfmt.toml: 120 columns, small heuristics at their maximum)
        lines += [one] if len(one) <= 120 else ["    Language {", *(f"        {f}," for f in fields), "    },"]
    return "\n".join([*lines, "];", ""])
