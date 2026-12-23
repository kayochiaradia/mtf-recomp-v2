"""Writes the settings the launcher's own window offers: launcher/core/src/rows.rs, from the settings table.

Why: the window and the game's menu must name, order, limit and hide the same settings; both are made from
cfg_table.toml, so a new row appears in both and none can drift (decision 0019).

How: every toggle, choice and slider of a tab page becomes a Row with its text keys written out (launcher/core/build.rs
embeds the texts this file names). Left to the game's menu: links and their pages, and rows whose values only a running
game knows (a list it does not write for the launcher).

doc: docs/dev/reference/launcher.md#the-settings
"""

from __future__ import annotations

import json

from settings_table import Row, Rule, Table, section_label

OUT = "launcher/core/src/rows.rs"
KINDS = ("toggle", "choice", "slider")
FACTS = ("gpus", "displays", "display-modes")   # the lists the game writes for the launcher (cfg_facts.c)
LISTS = ("", *FACTS, "window-size-now")   # window-size-now adds only the size of a window that is open
WIDTH = 120

HEAD = """//! The settings the launcher's window offers, in the menu's order: written by `tools/settings/gen.py` from
//! `runtime/core/base/cfg_table.toml` (do not edit; `gen.py --check` fails when it differs).
//! doc: docs/dev/reference/launcher.md#the-settings

use crate::settings::{Alias, Choice, Kind, Page, Row, Rule, Section, Type};
"""


def _s(v: str) -> str:
    return json.dumps(v, ensure_ascii=False)


def _list(items: list[str], indent: int, head: str, tail: str = ",") -> list[str]:
    """head &[items]tail as cargo fmt writes it: on one line when it fits, else an item a line."""
    pad = " " * indent
    one = f"{pad}{head}&[{', '.join(items)}]{tail}"
    if len(one) <= WIDTH:
        return [one]
    return [f"{pad}{head}&[", *(f"{pad}    {i}," for i in items), f"{pad}]{tail}"]


def _rule(rule: Rule) -> str:
    if rule.capability:
        return f"Rule::Has({_s(rule.capability)})"
    kind = "IsNot" if rule.negate else "Is"
    return f"Rule::{kind}({_s(rule.setting)}, &[{', '.join(_s(v) for v in rule.values)}])"


def _kind(r: Row) -> str:
    if r.kind == "slider":
        return f"Kind::Slider {{ lo: {r.lo}, hi: {r.hi}, step: {r.step}, unit: {_s(r.unit)} }}"
    return "Kind::Toggle" if r.kind == "toggle" else "Kind::Choice"


def _row(r: Row, t: Table) -> list[str]:
    o = t.option(r.setting)
    choices = [f"Choice {{ value: {_s(c.value)}, label: {_s(c.label)}, needs: {_s(c.capability)} }}"
               for c in r.choices if r.kind == "choice"]
    out = ["    Row {", f"        key: {_s(r.setting)},", f"        page: {_s(r.page)},",
           f"        section: {_s(r.section)},", f"        label: {_s(r.label)},", f"        help: {_s(r.help)},",
           f"        kind: {_kind(r)},", f"        ty: Type::{o.type.capitalize()},",
           f"        default: {_s(o.default)},", f"        min: {o.min},", f"        max: {o.max},"]
    out += _list(choices, 8, "choices: ")
    out += [f"        strict: {str(r.strict).lower()},",
            f"        list: {_s(r.list_name if r.list_name in FACTS else '')},"]
    out += _list([_rule(rule) for rule in r.rules], 8, "rules: ")
    return [*out, "    },"]


def offered(t: Table) -> list[Row]:
    tabs = {p.id for p in t.pages if p.tab}
    return [r for r in t.rows if r.page in tabs and r.kind in KINDS and r.setting and r.list_name in LISTS]


def rust_source(t: Table) -> str:
    rows = offered(t)
    out = [HEAD, "pub static PAGES: &[Page] = &["]
    for p in t.pages:
        used = [s for s in p.sections if any(r.page == p.id and r.section == s for r in rows)]
        if not p.tab or not used:
            continue
        out += ["    Page {", f"        id: {_s(p.id)},", f"        label: {_s(p.label)},",
                f"        notice: {_s(p.notice_key)},"]
        out += _list([f"Section {{ id: {_s(s)}, label: {_s(section_label(p.id, s))} }}" for s in used], 8, "sections: ")
        out.append("    },")
    out += ["];", "", "pub static ROWS: &[Row] = &["]
    for r in rows:
        out += _row(r, t)
    out += ["];", "", "pub static ALIASES: &[Alias] = &["]
    keys = {r.setting for r in rows}
    for a in t.aliases:
        if a.to not in keys:
            continue
        values = ", ".join(f"({_s(old)}, {_s(new)})" for old, new in a.values)
        fields = [f"key: {_s(a.key)}", f"ty: Type::{a.type.capitalize()}", f"to: {_s(a.to)}", f"values: &[{values}]"]
        one = f"    Alias {{ {', '.join(fields)} }},"
        out += [one] if len(one) <= WIDTH else ["    Alias {", *(f"        {f}," for f in fields), "    },"]
    return "\n".join([*out, "];", ""])
