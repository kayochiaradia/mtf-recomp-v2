"""Reads runtime/core/base/cfg_table.toml, the runtime's one settings table, into checked Python objects.

Why: one data file is the source of every option (command line, environment, default, check, --help) and of every
player setting's menu row; the C table, the player's settings page, the launcher's settings and the strings check are
all made from what this module reads, so each rule of the table is checked once, here (decision 0013).

How: `load(text, languages)` returns a `Table` or raises `TableError` with every problem found, one per line
(`languages`: the menu's language codes, the choices of a row with `languages = true`). `text_keys(table)` lists the
text keys the table names (docs/dev/reference/settings.md#text-keys), each with where it is used.

doc: docs/dev/reference/settings.md#the-table
"""

from __future__ import annotations

import re
import tomllib
from collections.abc import Sequence
from dataclasses import dataclass, field

TYPES = ("int", "bool", "str")
KINDS = ("toggle", "choice", "slider", "button", "link", "preset")
APPLIES = ("live", "restart")
NAME = re.compile(r"^[a-z0-9][a-z0-9-]*$")          # ids, capability and list names
CHOICE_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]*$")


class TableError(ValueError):
    pass


@dataclass
class Option:
    key: str
    env: str
    type: str
    default: str
    help: str
    min: int = 0
    max: int = 0
    row: int = -1   # index in Table.rows; -1: command line and environment only
    was_bool: bool = False   # an int that was a bool: old true/false and a bare --key read as 1/0 (#old-types)
    # the default in an installation (docs/dev/reference/install-folders.md): {data} and {program} are its folders;
    # None: the default holds there too
    installed: str | None = None


@dataclass
class Choice:
    value: str
    name: str
    label: str   # text key
    help: str    # text key, or "" (a toggle's on and off)
    capability: str = ""   # a [[capability]] this PC must have for the menu to offer the value; "" none
    launcher: bool = True   # the static launcher has no device probe


@dataclass
class Level:
    """A preset row's level: the value it gives each row under the preset (docs/dev/reference/settings.md#presets)."""
    name: str
    label: str                 # text key
    help: str                  # text key
    values: dict[str, str]     # setting key -> value, one for each row under the preset


@dataclass
class Rule:
    setting: str = ""          # a setting's key, or "" for a capability
    values: list[str] = field(default_factory=list)
    negate: bool = False
    capability: str = ""
    launcher: bool = True
    launcher_value: str = ""   # the one remaining value of a launcher-visible setting rule


@dataclass
class Row:
    id: str
    setting: str               # the option's key, or "" for a link or button without a value
    page: str
    section: str
    kind: str
    applies: str
    order: int = 0
    choices: list[Choice] = field(default_factory=list)
    list_name: str = ""     # a [[list]] whose items follow the choices
    lo: int = 0
    hi: int = 0
    step: int = 0
    unit: str = ""
    opens: str = ""
    rules: list[Rule] = field(default_factory=list)
    strict: bool = False
    restore: bool = True
    launcher: bool = False
    advanced: bool = False
    under: str = ""            # the preset row (its id) this row is under: indented, and set by its levels
    levels: list[Level] = field(default_factory=list)   # a preset's
    members: list[str] = field(default_factory=list)    # a preset's rows (setting keys), in menu order

    @property
    def label(self) -> str:
        return f"setting.{self.id}.label"

    @property
    def help(self) -> str:
        return f"setting.{self.id}.help"

    @property
    def custom(self) -> tuple[str, str]:
        """A preset's value Custom: its label and help keys."""
        return f"setting.{self.id}.choice.custom", f"setting.{self.id}.choice.custom.help"

    @property
    def value_texts(self) -> tuple[str, str]:
        """A link with a value: the texts for its value at the default and changed."""
        if self.kind == "link" and self.setting:
            return f"setting.{self.id}.value.default", f"setting.{self.id}.value.changed"
        return "", ""


@dataclass
class Page:
    id: str
    tab: bool
    notice: bool
    advanced: bool
    sections: list[str]

    @property
    def label(self) -> str:
        return f"page.{self.id}"

    @property
    def notice_key(self) -> str:
        return f"page.{self.id}.notice" if self.notice else ""


@dataclass
class Alias:
    """An old name of an option (its command-line key, environment variable and settings-file key): each old value is
    read as a value of the option that replaced it (docs/dev/reference/settings.md#old-names)."""
    key: str
    env: str
    type: str
    to: str
    values: list[tuple[str, str]]   # (old, new)
    help: str


@dataclass
class Table:
    options: list[Option]
    rows: list[Row]          # in menu order: by page, section, then the file's order
    pages: list[Page]
    capabilities: list[str]
    lists: list[str]
    aliases: list[Alias] = field(default_factory=list)

    def option(self, key: str) -> Option:
        return next(o for o in self.options if o.key == key)

    def page(self, pid: str) -> Page:
        return next(p for p in self.pages if p.id == pid)

    def sections(self) -> list[tuple[str, str]]:
        """Every (page, section) in order: by page, then the page's order."""
        return [(p.id, s) for p in self.pages for s in p.sections]


def section_label(page: str, section: str) -> str:
    return f"section.{page}.{section}" if section else ""


def _int(v: object, what: str, errors: list[str]) -> int:
    if isinstance(v, bool) or not isinstance(v, int):
        errors.append(f"{what}: a whole number is needed, not {v!r}")
        return 0
    return v


def value_ok(o: Option, v: str) -> str:
    """Why v is not a value option o takes from the settings file or the menu ("" when it is)."""
    if o.type == "bool":
        return "" if v in ("0", "1") else "not 0 or 1"
    if o.type == "int":
        if not re.fullmatch(r"-?[0-9]+", v):
            return "not a whole number"
        n = int(v)
        return "" if o.min <= n <= o.max else f"outside {o.min} to {o.max}"
    return "" if v else "empty"


def _options(raw: list[dict], errors: list[str]) -> list[Option]:
    out: list[Option] = []
    keys: set[str] = set()
    envs: set[str] = set()
    for n, d in enumerate(raw, 1):
        what = f"option {n} ({d.get('key', '?')})"
        extra = set(d) - {"key", "env", "type", "default", "min", "max", "help", "was_bool", "installed"}
        if extra:
            errors.append(f"{what}: unknown fields {sorted(extra)}")
        try:
            o = Option(d["key"], d["env"], d["type"], d["default"], d["help"])
        except KeyError as e:
            errors.append(f"{what}: {e.args[0]} is missing")
            continue
        if not NAME.match(o.key) or o.key in keys:
            errors.append(f"{what}: the key is not a lower-case name or is used twice")
        if not re.fullmatch(r"[A-Z][A-Z0-9_]*", o.env) or o.env in envs:
            errors.append(f"{what}: the environment name {o.env!r} is not upper case or is used twice")
        keys.add(o.key)
        envs.add(o.env)
        if o.type not in TYPES:
            errors.append(f"{what}: type {o.type!r} is not one of {TYPES}")
        if not o.help:
            errors.append(f"{what}: help is empty")
        if o.type in ("int", "bool"):
            o.min = _int(d.get("min"), f"{what}: min", errors)
            o.max = _int(d.get("max"), f"{what}: max", errors)
            if o.type == "bool" and (o.min, o.max) != (0, 1):
                errors.append(f"{what}: a bool takes min 0 and max 1")
        elif "min" in d or "max" in d:
            errors.append(f"{what}: a str has no min or max")
        o.was_bool = d.get("was_bool", False)
        if o.was_bool is not False and (o.was_bool is not True or o.type != "int" or not (o.min <= 0 and o.max >= 1)):
            errors.append(f"{what}: was_bool = true is for an int whose range holds 0 and 1 (it was a bool)")
        if not isinstance(o.default, str):
            errors.append(f"{what}: default is written as a string")
        elif o.type != "str" and (why := value_ok(o, o.default)):   # a str's default may be "" (none)
            errors.append(f"{what}: default {o.default!r} is {why}")
        _installed(o, d.get("installed"), what, errors)
        out.append(o)
    return out


PLACES = ("{data}", "{program}")   # an installed default's folders (runtime/core/base/folders.h)


def _installed(o: Option, v: object, what: str, errors: list[str]) -> None:
    """o.installed from the table, checked: a '@' default (a folder of the checkout) must say where it is in an
    installation, in {data} (written) or {program} (read beside the executable)."""
    if v is None:
        if o.default.startswith("@"):
            errors.append(f"{what}: a default under the checkout ('@') needs installed = \"{{data}}/...\" or "
                          "\"{program}/...\" (docs/dev/reference/install-folders.md)")
        return
    if not isinstance(v, str) or not v:
        errors.append(f"{what}: installed is a non-empty string")
        return
    o.installed = v
    if "@" in v or re.sub("|".join(re.escape(p) for p in PLACES), "", v).count("{"):
        errors.append(f"{what}: installed {v!r} names a folder only as {{data}} or {{program}} (no '@', no other "
                      "{name})")
    if o.type != "str" and (why := value_ok(o, v)):
        errors.append(f"{what}: installed {v!r} is {why}")


def _aliases(raw: list[dict], options: list[Option], rows: list[Row], errors: list[str]) -> list[Alias]:
    out: list[Alias] = []
    opts = {o.key: o for o in options}
    taken = {o.key for o in options} | {o.env for o in options}
    for n, d in enumerate(raw, 1):
        what = f"alias {n} ({d.get('key', '?')})"
        if extra := set(d) - {"key", "env", "type", "to", "values", "help"}:
            errors.append(f"{what}: unknown fields {sorted(extra)}")
        try:
            a = Alias(d["key"], d["env"], d["type"], d["to"], [], d["help"])
        except KeyError as e:
            errors.append(f"{what}: {e.args[0]} is missing")
            continue
        if not NAME.match(a.key) or a.key in taken:
            errors.append(f"{what}: the key is not a lower-case name, or an option or another alias has it")
        if not re.fullmatch(r"[A-Z][A-Z0-9_]*", a.env) or a.env in taken:
            errors.append(f"{what}: the environment name {a.env!r} is not upper case, or is used already")
        taken |= {a.key, a.env}
        if a.type not in TYPES:
            errors.append(f"{what}: type {a.type!r} is not one of {TYPES}")
        if not a.help:
            errors.append(f"{what}: help is empty")
        target = opts.get(a.to)
        if target is None:
            errors.append(f"{what}: no option {a.to!r} to read it as")
            continue
        row = rows[target.row] if target.row >= 0 else None
        strict = [c.value for c in row.choices] if row is not None and row.strict else None
        old_type = Option(a.key, a.env, a.type, "", "", 0, 1) if a.type == "bool" else None
        for v in d.get("values", []):
            if not isinstance(v, dict) or set(v) != {"old", "new"}:
                errors.append(f"{what}: a value is {{old, new}}, not {v!r}")
                continue
            old, new = v["old"], v["new"]
            if old_type is not None and (why := value_ok(old_type, old)):
                errors.append(f"{what}: old value {old!r} is {why}")
            if (why := value_ok(target, new)) or (strict is not None and new not in strict):
                errors.append(f"{what}: {new!r} is not a value of {a.to} ({why or 'not one of its choices'})")
            a.values.append((old, new))
        olds = [o for o, _ in a.values]
        if not olds or len(set(olds)) != len(olds):
            errors.append(f"{what}: the old values are listed once each, at least one")
        if a.type == "bool" and sorted(olds) != ["0", "1"]:
            errors.append(f"{what}: a bool alias maps both 0 and 1")
        out.append(a)
    return out


def _rule(d: dict, what: str, opts: dict[str, Option], caps: list[str], errors: list[str]) -> Rule | None:
    if set(d) == {"capability"}:
        if d["capability"] not in caps:
            errors.append(f"{what}: capability {d['capability']!r} is not declared")
        return Rule(capability=d["capability"])
    keys = set(d) - {"setting", "launcher"}
    if not isinstance(d.get("launcher", True), bool):
        errors.append(f"{what}: a rule's launcher must be true or false")
    if "setting" not in d or len(keys) != 1 or keys & {"is", "is_not"} != keys:
        errors.append(f"{what}: a rule is {{capability = ...}} or {{setting = ..., is | is_not = [...]}}")
        return None
    negate = "is_not" in d
    values = d["is_not" if negate else "is"]
    o = opts.get(d["setting"])
    if o is None or o.row < 0:
        errors.append(f"{what}: {d['setting']!r} is not a player setting")
        return None
    if not isinstance(values, list) or not values or not all(isinstance(v, str) for v in values):
        errors.append(f"{what}: the values are a list of strings, as the setting stores them")
        return None
    for v in values:
        if why := value_ok(o, v):
            errors.append(f"{what}: {v!r} is {why} for {o.key}")
    return Rule(setting=o.key, values=values, negate=negate, launcher=d.get("launcher", True))


def _choices(d: dict, row: Row, o: Option | None, what: str, errors: list[str],
             languages: Sequence[str] | None) -> list[Choice]:
    if row.kind == "toggle":
        if "choices" in d:
            errors.append(f"{what}: a toggle has no choices (its texts are value.on and value.off)")
        return [Choice("1", "on", "value.on", ""), Choice("0", "off", "value.off", "")]
    out: list[Choice] = []
    shared = d.get("choice_help", "")
    choices = list(d.get("choices", []))
    if "languages" in d:   # then one choice per menu language, its label the language's own name
        if d["languages"] is not True or row.kind != "choice" or not shared:
            errors.append(f"{what}: languages = true (a choice per menu language, after the row's own) is for a choice "
                          "row with a choice_help")
        elif languages is None:
            errors.append(f"{what}: its choices end with the menu languages, and no list of them was given")
        else:
            choices += [{"value": code, "label": f"language.{code}"} for code in languages]
    for c in choices:
        extra = set(c) - {"value", "name", "label", "help", "capability", "launcher"}
        if extra or "value" not in c:
            errors.append(f"{what}: a choice is {{value, name?, label?, help?, launcher?, capability?}}, not {c!r}")
            continue
        value = c["value"]
        name = c.get("name", value)
        if not CHOICE_NAME.match(name) or any(x.name == name for x in out):
            errors.append(f"{what}: choice name {name!r} is not a plain name or is used twice")
        if o is not None and (why := value_ok(o, value)):
            errors.append(f"{what}: choice {value!r} is {why}")
        own = f"setting.{row.id}.choice.{name}"
        label = c.get("label", own)
        # A choice with a shared label (a language's own name) takes the row's shared help, unless it names its own.
        help_ = c.get("help", shared if "label" in c and shared else f"{own}.help")
        launch = c.get("launcher", True)
        if not isinstance(launch, bool) or (not launch and not c.get("capability")):
            errors.append(f"{what}: launcher must be true or false, and only a choice needing a capability may omit it")
        out.append(Choice(value, name, label, help_, c.get("capability", ""), launch))
    return out


def _row(d: dict, n: int, pages: dict[str, Page], opts: dict[str, Option], errors: list[str],
         languages: Sequence[str] | None) -> Row | None:
    what = f"row {n} ({d.get('setting') or d.get('id', '?')})"
    known = {"setting", "id", "page", "section", "kind", "applies", "choices", "choice_help", "list", "lo", "hi",
             "step", "unit", "opens", "visible", "launcher", "restore", "advanced", "levels", "under", "languages"}
    if extra := set(d) - known:
        errors.append(f"{what}: unknown fields {sorted(extra)}")
    if ("setting" in d) == ("id" in d):
        errors.append(f"{what}: a row names a setting or, without a value, an id: one of them")
        return None
    setting = d.get("setting", "")
    rid = setting or d["id"]
    o = opts.get(setting) if setting else None
    if setting and o is None:
        errors.append(f"{what}: no option {setting!r}")
        return None
    if not NAME.match(rid):
        errors.append(f"{what}: the id is not a lower-case name")
    page = pages.get(d.get("page", ""))
    if page is None:
        errors.append(f"{what}: page {d.get('page')!r} is not declared")
        return None
    row = Row(rid, setting, page.id, d.get("section", ""), d.get("kind", ""), d.get("applies", ""))
    if row.section not in page.sections:
        errors.append(f"{what}: section {row.section!r} is not one of page {page.id}'s {page.sections}")
    if row.kind not in KINDS:
        errors.append(f"{what}: kind {row.kind!r} is not one of {KINDS}")
    if setting:
        if row.applies not in APPLIES:
            errors.append(f"{what}: applies must be one of {APPLIES}")
    elif "applies" in d:
        errors.append(f"{what}: a row without a value has no applies")
    kinds = {"toggle": ("bool",), "choice": ("int", "str"), "slider": ("int",), "link": ("str",)}
    if o is not None and o.type not in kinds.get(row.kind, ()):
        errors.append(f"{what}: a {row.kind} cannot show a {o.type} setting")
    if row.kind in ("toggle", "choice", "slider") and not setting:
        errors.append(f"{what}: a {row.kind} needs a setting")
    row.choices = _choices(d, row, o, what, errors, languages)
    row.list_name = d.get("list", "")
    if row.kind == "choice" and not row.choices and not row.list_name:
        errors.append(f"{what}: a choice row needs choices or a list")
    if row.kind != "choice" and (row.list_name or ("choices" in d and row.kind != "toggle")):
        errors.append(f"{what}: only a choice row has choices or a list")
    if o is not None and row.choices and not o.default.startswith("@"):
        if o.default not in [c.value for c in row.choices]:
            errors.append(f"{what}: the default {o.default!r} (what the console does) is not one of the choices")
    row.strict = row.kind == "choice" and not row.list_name
    if o is not None and o.type == "int" and row.strict and row.choices:
        # the row's choices are the one list of the values (review of 2026-12-20): the range follows them
        values = [int(c.value) for c in row.choices if c.value.lstrip("-").isdigit()]
        if values and (o.min, o.max) != (min(values), max(values)):
            errors.append(f"{what}: {o.key}'s min and max ({o.min} to {o.max}) are not its choices' "
                          f"({min(values)} to {max(values)})")
    if row.kind == "slider":
        row.lo, row.hi, row.step = (_int(d.get(k), f"{what}: {k}", errors) for k in ("lo", "hi", "step"))
        row.unit = d.get("unit", "")
        if o is not None and not (o.min <= row.lo < row.hi <= o.max and row.step > 0):
            errors.append(f"{what}: lo, hi and step do not fit {o.key}'s range {o.min} to {o.max}")
        elif o is not None and (int(o.default) - row.lo) % row.step:
            errors.append(f"{what}: the default is not on the slider's steps")
    elif {"lo", "hi", "step", "unit"} & set(d):
        errors.append(f"{what}: lo, hi, step and unit are a slider's")
    row.opens = d.get("opens", "")
    if row.kind == "link":
        target = pages.get(row.opens)
        if target is None or target.tab:
            errors.append(f"{what}: a link opens a declared page that is not a tab, not {row.opens!r}")
    elif row.opens:
        errors.append(f"{what}: only a link opens a page")
    row.restore = d.get("restore", True)
    row.advanced = d.get("advanced", page.advanced)
    row.under = d.get("under", "")
    if row.kind == "preset":
        if setting:
            errors.append(f"{what}: a preset has no setting of its own (its value is its rows')")
        if row.under:
            errors.append(f"{what}: a preset is not under another")
    elif "levels" in d:
        errors.append(f"{what}: only a preset has levels")
    # The launcher's rows here are its choice rows: a slider would be its "slider" kind, not written yet. A preset is
    # one launcher setting whose choices set every row under it.
    valued = bool(setting) or row.kind == "preset"
    row.launcher = d.get("launcher", valued and page.tab and row.kind != "slider")
    if row.launcher and not (valued and page.tab and row.kind != "slider"):
        errors.append(f"{what}: only a setting or a preset on a tab, not a slider, can be in the launcher")
    row.rules = []
    return row


def _choice_capabilities(row: Row, opts: dict[str, Option], caps: list[str], what: str, errors: list[str]) -> None:
    """A value offered only where this PC has a capability (docs/dev/reference/settings.md#values-a-pc-may-lack): the
    capability is declared, and the default needs none (it is what a PC without the capability gets)."""
    for c in row.choices:
        if not c.capability:
            continue
        if c.capability not in caps:
            errors.append(f"{what}: choice {c.value!r} needs capability {c.capability!r}, which is not declared")
        if row.kind != "choice" or row.list_name:
            errors.append(f"{what}: only a choice row without a list offers a value by capability")
        if row.setting and c.value == opts[row.setting].default:
            errors.append(f"{what}: the default {c.value!r} cannot need a capability (a PC without it gets it)")


def load(text: str, languages: Sequence[str] | None = None) -> Table:
    """The table in text (cfg_table.toml's), checked: raises TableError naming every problem. languages: the menu's
    language codes (menu_languages.py), for a row with `languages = true`."""
    errors: list[str] = []
    try:
        data = tomllib.loads(text)
    except tomllib.TOMLDecodeError as e:
        raise TableError(f"not TOML: {e}") from e
    if extra := set(data) - {"capability", "list", "page", "option", "row", "alias"}:
        errors.append(f"unknown top-level entries {sorted(extra)}")
    caps = [c["name"] for c in data.get("capability", [])]
    lists = [c["name"] for c in data.get("list", [])]
    for kind, names in (("capability", caps), ("list", lists)):
        if len(set(names)) != len(names) or not all(NAME.match(x) for x in names):
            errors.append(f"the {kind} names are not unique lower-case names: {names}")
    pages: dict[str, Page] = {}
    for d in data.get("page", []):
        p = Page(d.get("id", ""), d.get("tab", False), d.get("notice", False), d.get("advanced", False),
                 d.get("sections", []))
        if extra := set(d) - {"id", "tab", "notice", "advanced", "sections"}:
            errors.append(f"page {p.id}: unknown fields {sorted(extra)}")
        if not NAME.match(p.id) or p.id in pages:
            errors.append(f"page {p.id!r}: not a lower-case name, or declared twice")
        if len(set(p.sections)) != len(p.sections) or not all(s == "" or NAME.match(s) for s in p.sections):
            errors.append(f"page {p.id}: sections are unique lower-case names ('' for an untitled top)")
        pages[p.id] = p
    tabs = [p for p in pages.values() if p.tab]
    if any(a.advanced and not b.advanced for a, b in zip(tabs, tabs[1:], strict=False)):
        errors.append("the advanced tabs come after every other tab")
    options = _options(data.get("option", []), errors)
    opts = {o.key: o for o in options}
    raw_rows = data.get("row", [])
    for d in raw_rows:   # which options are player settings, before the rules that name them are read
        if d.get("setting") in opts:
            if opts[d["setting"]].row >= 0:
                errors.append(f"{d['setting']}: two rows show it")
            opts[d["setting"]].row = 0
    rows: list[Row] = []
    for n, d in enumerate(raw_rows, 1):
        row = _row(d, n, pages, opts, errors, languages)
        if row is None:
            continue
        what = f"row {n} ({row.id})"
        for r in d.get("visible", []):
            rule = _rule(r, what, opts, caps, errors)
            if rule is not None:
                row.rules.append(rule)
        if row.list_name and row.list_name not in lists:
            errors.append(f"{what}: list {row.list_name!r} is not declared")
        _choice_capabilities(row, opts, caps, what, errors)
        if any(x.id == row.id for x in rows):
            errors.append(f"{what}: the id is used twice")
        rows.append(row)
    where = {s: i for i, s in enumerate((p.id, s) for p in pages.values() for s in p.sections)}
    rows.sort(key=lambda r: where.get((r.page, r.section), len(where)))   # stable: the file's order in a section
    for i, r in enumerate(rows):
        r.order = sum(1 for x in rows[:i] if (x.page, x.section) == (r.page, r.section))
        if r.setting:
            opts[r.setting].row = i
    for o in options:
        if o.installed is not None and o.row >= 0:
            errors.append(f"option {o.key}: a player setting has one default everywhere (no installed): the player "
                          "changes it in the menu")
    for (pid, s), _ in where.items():
        if not any((r.page, r.section) == (pid, s) for r in rows):
            errors.append(f"page {pid}: section {s!r} has no row (declare it with its first row)")
    for r in rows:
        for rule in r.rules if r.launcher else []:
            # The launcher greys a setting out unless keys have values: one value, of a setting it shows too.
            if not rule.setting or not rule.launcher:
                continue
            index = opts[rule.setting].row
            parent = rows[index] if index >= 0 else None
            hidden = {c.value for c in parent.choices if not c.launcher} if parent else set()
            offered = [value for value in rule.values if value not in hidden]
            if parent and parent.launcher and not rule.negate and len(offered) == 1:
                rule.launcher_value = offered[0]
            else:
                errors.append(f"row {r.id}: its rule on {rule.setting} cannot be the launcher's (one value of a "
                              "launcher setting): set launcher = false or change the rule")
    opened = {r.opens for r in rows if r.kind == "link"}
    for p in pages.values():
        if not p.tab and p.id not in opened:
            errors.append(f"page {p.id}: not a tab and no link opens it")
    for r in rows:
        if r.kind == "preset":
            _preset(r, next(d for d in raw_rows if d.get("id") == r.id), rows, opts, errors)
        elif r.under and not any(x.id == r.under and x.kind == "preset" for x in rows):
            errors.append(f"row {r.id}: under {r.under!r}, which is not a preset row")
    aliases = _aliases(data.get("alias", []), options, rows, errors)
    if errors:
        raise TableError("\n".join(errors))
    return Table(options, rows, list(pages.values()), caps, lists, aliases)


def _level_value_why(r: Row, o: Option, v: object) -> str:
    """Why v is not a value a level may give row r (showing option o); "" when it is."""
    if not isinstance(v, str):
        return "not written as a string"
    if why := value_ok(o, v):
        return why
    if r.strict and v not in [c.value for c in r.choices]:
        return "not one of its choices"
    if r.kind == "slider" and not (r.lo <= int(v) <= r.hi and (int(v) - r.lo) % r.step == 0):
        return "not on its slider"
    return ""


def _preset(p: Row, d: dict, rows: list[Row], opts: dict[str, Option], errors: list[str]) -> None:
    """A preset row's levels, checked against the rows under it (docs/dev/reference/settings.md#presets)."""
    what = f"preset {p.id}"
    members = [r for r in rows if r.under == p.id]
    p.members = [r.setting for r in members]
    for r in members:
        if not r.setting or r.kind not in ("toggle", "choice", "slider"):
            errors.append(f"{what}: {r.id} is under it but is not a toggle, choice or slider with a setting")
        elif (r.page, r.section) != (p.page, p.section) or r.order < p.order:
            errors.append(f"{what}: {r.id} is under it but not after it in its section")
    if len(members) < 2:
        errors.append(f"{what}: a preset sets two rows or more (one row's preset is that row again)")
    p.applies = "restart" if any(r.applies == "restart" for r in members) else "live"
    raw = d.get("levels", [])
    if not isinstance(raw, list) or len(raw) < 2:
        errors.append(f"{what}: a preset has two levels or more")
        raw = raw if isinstance(raw, list) else []
    by_key = {r.setting: r for r in members if r.setting}
    for n, lv in enumerate(raw, 1):
        if not isinstance(lv, dict) or set(lv) != {"name", "set"} or not isinstance(lv["set"], dict):
            errors.append(f"{what}: level {n} is {{name, set = {{key = value, ...}}}}, not {lv!r}")
            continue
        name = lv["name"]
        if not isinstance(name, str) or not CHOICE_NAME.match(name) or name == "custom" \
                or any(x.name == name for x in p.levels):
            errors.append(f"{what}: level name {name!r} is not a plain name, is used twice or is custom (Custom is "
                          "every other combination)")
        own = f"setting.{p.id}.choice.{name}"
        level = Level(str(name), own, f"{own}.help", {})
        for k, v in lv["set"].items():
            r = by_key.get(k)
            if r is None:
                errors.append(f"{what}: level {name} sets {k}, which is not a row under it")
            elif why := _level_value_why(r, opts[k], v):
                errors.append(f"{what}: level {name} gives {k} {v!r}: {why}")
            else:
                level.values[k] = v
        if set(lv["set"]) != set(by_key):
            errors.append(f"{what}: level {name} does not set the same rows as the preset has under it "
                          f"({sorted(by_key)})")
        if any(x.values == level.values for x in p.levels):
            errors.append(f"{what}: level {name} gives the same values as another level")
        p.levels.append(level)
    defaults = {k: opts[k].default for k in by_key}
    if p.levels and not any(x.values == defaults for x in p.levels):
        errors.append(f"{what}: no level is every row's default ({defaults}): the preset's default is that level")


def text_keys(t: Table) -> dict[str, str]:
    """Every text key the table names, with where (for the messages of the strings check)."""
    keys: dict[str, str] = {}
    for p in t.pages:
        keys[p.label] = f"page {p.id}"
        if p.notice:
            keys[p.notice_key] = f"page {p.id}'s notice"
        for s in p.sections:
            if s:
                keys[section_label(p.id, s)] = f"page {p.id}, section {s}"
    for r in t.rows:
        keys[r.label] = keys[r.help] = f"row {r.id}"
        for c in r.choices:
            keys[c.label] = f"row {r.id}, choice {c.name}"
            if c.help:
                keys[c.help] = f"row {r.id}, choice {c.name}"
        for k in r.value_texts:
            if k:
                keys[k] = f"row {r.id}'s value"
        for lv in r.levels:
            keys[lv.label] = keys[lv.help] = f"preset {r.id}, level {lv.name}"
        if r.kind == "preset":
            for k in r.custom:
                keys[k] = f"preset {r.id}, Custom"
        if r.unit:
            keys[r.unit] = f"row {r.id}'s unit"
    for c in t.capabilities:
        keys[f"capability.{c}"] = f"capability {c}"
    return keys


def hooks_names(header: str, prefix: str) -> list[str]:
    """The names of an enum of cfg_hooks.h (CFG_CAP_ or CFG_LIST_), as the table writes them, in order."""
    names = re.findall(rf"^\s*{prefix}([A-Z0-9_]+)\s*,", header, re.M)
    return [n.lower().replace("_", "-") for n in names if n != "COUNT"]
