"""Tests for tools/settings (the settings table's generator), on made-up tables and a made-up repository, and on the
real table: it loads, its strings are complete, and what is committed is what it gives."""

import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path

from _load import ROOT, load

table = load("tools/settings/settings_table.py", "settings_table")
emit = load("tools/settings/settings_emit.py", "settings_emit")
gen = load("tools/settings/gen.py", "settings_gen")
langs = load("tools/settings/menu_languages.py", "settings_menu_languages")
strings_c = load("tools/settings/strings_c.py", "settings_strings_c")
todo = load("tools/settings/strings_todo.py", "settings_strings_todo")

HOOKS = """typedef enum {
    CFG_CAP_GAMEPAD,   // a gamepad
    CFG_CAP_COUNT
} CfgCapability;
typedef enum {
    CFG_LIST_CONTROLLERS,
    CFG_LIST_COUNT
} CfgList;
"""

TABLE = """
[[capability]]
name = "gamepad"
owner = "runtime/input"

[[list]]
name = "controllers"
owner = "runtime/input"

[[page]]
id = "main"
tab = true
sections = ["top"]

[[page]]
id = "adv"
tab = true
notice = true
advanced = true
sections = ["diag"]

[[page]]
id = "sub"
sections = [""]

[[option]]
key = "speed"
env = "MTF_SPEED"
type = "int"
default = "5"
min = 1
max = 10
help = "a number"

[[option]]
key = "mode"
env = "MTF_MODE"
type = "str"
default = "a"
help = "a word"

[[option]]
key = "loud"
env = "MTF_LOUD"
type = "bool"
default = "1"
min = 0
max = 1
help = "a switch"

[[option]]
key = "who"
env = "MTF_WHO"
type = "str"
default = "auto"
help = "a controller"

[[option]]
key = "dir"
env = "MTF_DIR"
type = "str"
default = "@build/x"
help = "a folder, command line only"
installed = "{data}/x"

[[row]]
setting = "loud"
page = "adv"
section = "diag"
kind = "toggle"
applies = "live"
visible = [{ setting = "mode", is = ["b"] }]

[[row]]
setting = "who"
page = "sub"
section = ""
kind = "choice"
applies = "restart"
choices = [{ value = "auto" }]
list = "controllers"
restore = false

[[row]]
setting = "mode"
page = "main"
section = "top"
kind = "choice"
applies = "restart"
choices = [{ value = "a" }, { value = "b", name = "bee" }]

[[row]]
setting = "speed"
page = "main"
section = "top"
kind = "slider"
applies = "live"
lo = 1
hi = 10
step = 1

[[row]]
id = "more"
page = "main"
section = "top"
kind = "link"
opens = "sub"
"""


def strings_for(t) -> dict[str, str]:
    return {k: f"text of {k}" for k in table.text_keys(t)}


class TableTests(unittest.TestCase):
    def test_loads_in_menu_order(self):
        t = table.load(TABLE)
        self.assertEqual([r.id for r in t.rows], ["mode", "speed", "more", "loud", "who"])
        self.assertEqual([r.order for r in t.rows], [0, 1, 2, 0, 0])
        self.assertEqual({o.key: o.row for o in t.options}, {"speed": 1, "mode": 0, "loud": 3, "who": 4, "dir": -1})
        mode, _, _, loud, who = t.rows
        self.assertTrue(mode.strict and not who.strict)      # fixed choices; a list's row is open
        self.assertTrue(loud.advanced and not mode.advanced)  # from its page
        self.assertTrue(mode.launcher and not who.launcher)   # on a tab, or not
        self.assertFalse(who.restore)
        self.assertEqual([c.value for c in loud.choices], ["1", "0"])
        self.assertEqual(mode.choices[1].label, "setting.mode.choice.bee")

    def test_text_keys(self):
        keys = table.text_keys(table.load(TABLE))
        for k in ("page.adv.notice", "section.main.top", "setting.mode.choice.bee.help", "setting.more.label",
                  "value.on", "capability.gamepad"):
            self.assertIn(k, keys)
        self.assertNotIn("section.sub.", keys)   # an untitled section has no text

    def bad(self, *pairs: str) -> str:
        text = TABLE
        for old, new in zip(pairs[::2], pairs[1::2], strict=True):
            self.assertIn(old, text)
            text = text.replace(old, new, 1)
        with self.assertRaises(table.TableError) as e:
            table.load(text)
        return str(e.exception)

    def test_an_int_choice_row_holds_the_one_list_of_values(self):
        # the option's min and max follow the row's choices (frame-rate-cap: the rates live in the row alone)
        slider = 'kind = "slider"\napplies = "live"\nlo = 1\nhi = 10\nstep = 1'
        choice = 'kind = "choice"\napplies = "live"\nchoices = [{ value = "1" }, { value = "5" }, { value = "%s" }]'
        self.assertIn("min and max (1 to 10) are not its choices' (1 to 9)", self.bad(slider, choice % "9"))
        table.load(TABLE.replace(slider, choice % "10", 1))

    def test_refusals(self):
        self.assertIn("unknown fields", self.bad('kind = "slider"', 'kind = "slider"\ncolour = 1'))
        self.assertIn("is not one of the choices", self.bad('default = "a"', 'default = "c"'))
        self.assertIn("applies must be", self.bad('applies = "live"\nlo', 'lo'))
        self.assertIn("not a player setting", self.bad('is = ["b"]', 'is = ["b"] }, { setting = "dir", is = ["x"]'))
        self.assertIn("has no row", self.bad('sections = ["top"]', 'sections = ["top", "empty"]'))
        first_advanced = ('id = "main"\ntab = true', 'id = "main"\ntab = true\nadvanced = true',
                          'notice = true\nadvanced = true', 'notice = true')
        self.assertIn("advanced tabs come after", self.bad(*first_advanced))
        self.assertIn("not a tab", self.bad('opens = "sub"', 'opens = "main"'))
        lost = 'opens = "sub"\n[[page]]\nid = "lost"\nsections = []\n'
        self.assertIn("no link opens it", self.bad('opens = "sub"\n', lost))
        self.assertIn("default is not on the slider", self.bad("step = 1", "step = 3"))
        self.assertIn("cannot show a int", self.bad('kind = "slider"', 'kind = "toggle"'))
        self.assertIn("capability 'mouse'", self.bad('{ setting = "mode", is = ["b"] }', '{ capability = "mouse" }'))
        self.assertIn("cannot be the launcher's", self.bad('is = ["b"]', 'is_not = ["b"]'))

    def test_values_a_pc_may_lack(self):
        """docs/dev/reference/settings.md#values-a-pc-may-lack: a choice offered only where the PC has a capability."""
        bee = '{ value = "b", name = "bee" }'
        t = table.load(TABLE.replace(bee, '{ value = "b", name = "bee", capability = "gamepad" }'))
        mode = next(r for r in t.rows if r.id == "mode")
        self.assertEqual([c.capability for c in mode.choices], ["", "gamepad"])
        c = emit.c_source(t)
        self.assertIn('{"a", "setting.mode.choice.a", "setting.mode.choice.a.help", 0},', c)
        self.assertIn('"setting.mode.choice.bee.help", CFG_NEEDS(CFG_CAP_GAMEPAD)},', c)
        page = " ".join(emit.user_page(t, strings_for(t)).split())
        self.assertIn("text of setting.mode.choice.bee.help Offered when text of capability.gamepad.", page)
        mouse = '{ value = "b", name = "bee", capability = "mouse" }'
        self.assertIn("not declared", self.bad(bee, mouse))
        default = '{ value = "a", capability = "gamepad" }'
        self.assertIn("cannot need a capability", self.bad('{ value = "a" }', default))
        auto = 'choices = [{ value = "auto" }]'
        listed = 'choices = [{ value = "auto" }, { value = "x", capability = "gamepad" }]'
        self.assertIn("without a list", self.bad(auto, listed))
        self.assertIn("capability?}", self.bad(bee, '{ value = "b", name = "bee", needs = "x" }'))

    def test_launcher_filters_device_choices(self):
        """The static launcher offers portable choices and projects conditions onto those choices only."""
        more = ('{ value = "b", name = "bee" }, '
                '{ value = "c", capability = "gamepad", launcher = false }')
        source = TABLE.replace('{ value = "b", name = "bee" }', more).replace('is = ["b"]', 'is = ["b", "c"]')
        t = table.load(source)
        entries = {r["id"]: r for r in emit.launcher(t, strings_for(t), None)["settings"]}
        self.assertEqual(len(entries["mode"]["choices"]), 2)
        self.assertEqual(entries["loud"]["when"], {"mode": '"b"'})
        self.assertIn("setting.mode.choice.c", emit.c_source(t))

    def test_installed_defaults(self):
        """docs/dev/reference/install-folders.md#the-defaults: a '@' default says where it is in an installation."""
        t = table.load(TABLE)
        self.assertEqual(t.option("dir").installed, "{data}/x")
        self.assertIsNone(t.option("mode").installed)
        self.assertIn("needs installed", self.bad('installed = "{data}/x"\n', ""))
        self.assertIn("only as {data} or {program}", self.bad('installed = "{data}/x"', 'installed = "{home}/x"'))
        self.assertIn("only as {data} or {program}", self.bad('installed = "{data}/x"', 'installed = "@build/x"'))
        self.assertIn("non-empty string", self.bad('installed = "{data}/x"', "installed = 3"))
        speed = 'max = 10\nhelp = "a number"'
        self.assertIn("installed '11' is", self.bad(speed, speed + '\ninstalled = "11"'))
        word = 'help = "a word"'
        self.assertIn("a player setting has one default", self.bad(word, word + '\ninstalled = "b"'))
        ok = table.load(TABLE.replace('installed = "{data}/x"', 'installed = "{program}/x"'))
        self.assertEqual(ok.option("dir").installed, "{program}/x")


ALIAS = """
[[alias]]
key = "fast"
env = "MTF_FAST"
type = "bool"
to = "mode"
values = [{ old = "1", new = "bee_value" }, { old = "0", new = "a" }]
help = "the old switch"
"""


class AliasTests(unittest.TestCase):
    """Old names (docs/dev/reference/settings.md#old-names): checked, written into the C table and the player's page."""

    def table(self, alias: str = ALIAS.replace("bee_value", "b")):
        return table.load(TABLE + alias)

    def test_loads(self):
        t = self.table()
        self.assertEqual([(a.key, a.to, a.values) for a in t.aliases], [("fast", "mode", [("1", "b"), ("0", "a")])])
        self.assertEqual(table.load(TABLE).aliases, [])

    def test_refusals(self):
        for alias, why in (
            (ALIAS, "not one of its choices"),                                   # mode's row is strict: a or b
            (ALIAS.replace('"fast"', '"speed"').replace("bee_value", "b"), "an option or another alias has it"),
            (ALIAS.replace('"MTF_FAST"', '"MTF_MODE"').replace("bee_value", "b"), "is used already"),
            (ALIAS.replace('to = "mode"', 'to = "colour"'), "no option 'colour'"),
            (ALIAS.replace('{ old = "1", new = "bee_value" }, ', ""), "maps both 0 and 1"),
            (ALIAS.replace('old = "1"', 'old = "0"').replace("bee_value", "b"), "listed once each"),
            (ALIAS.replace("bee_value", "b") + 'shade = "x"\n', "unknown fields"),
        ):
            with self.subTest(why=why), self.assertRaises(table.TableError) as e:
                table.load(TABLE + alias)
            self.assertIn(why, str(e.exception))

    def test_outputs(self):
        t = self.table()
        c = emit.c_source(t)
        self.assertIn('static const char *const OLD_fast[] = {"1", "0"};', c)
        self.assertIn('{"fast", "MTF_FAST", CFG_BOOL, 1 /* mode */, OLD_fast, NEW_fast, 2,', c)
        self.assertIn("COUNT(SECTIONS), ALIASES, COUNT(ALIASES)};", c)
        self.assertIn("COUNT(SECTIONS), ALIASES, 0};", emit.c_source(table.load(TABLE)))
        page = " ".join(emit.user_page(t, strings_for(t)).split())
        self.assertIn("## Old names", page)
        self.assertIn("`fast = true`: text of setting.mode.choice.bee (`b`)", page)


LEVEL = """
[[option]]
key = "level"
env = "MTF_LEVEL"
type = "int"
default = "1"
min = 0
max = 2
was_bool = true
help = "a level that was a switch"

[[row]]
setting = "level"
page = "main"
section = "top"
kind = "choice"
applies = "restart"
choices = [{ value = "0", name = "low" }, { value = "1", name = "mid" }, { value = "2", name = "high" }]
"""


class OldTypeTests(unittest.TestCase):
    """An int option that was a bool (docs/dev/reference/settings.md#old-types): checked, written into the C table and
    named on the player's page."""

    def test_loads_and_outputs(self):
        t = table.load(TABLE + LEVEL)
        self.assertTrue(t.option("level").was_bool)
        self.assertFalse(t.option("speed").was_bool)
        c = emit.c_source(t)
        self.assertIn('"a level that was a switch",\n     3, 1, NULL},', c)
        self.assertIn('{"speed", "MTF_SPEED", CFG_INT, "5", 1, 10,\n     "a number",\n     1, 0, NULL},', c)
        page = " ".join(emit.user_page(t, strings_for(t)).split())
        self.assertIn("An earlier version's `true` (on) reads as text of setting.level.choice.mid, its `false` (off) "
                      "as text of setting.level.choice.low.", page)

    def test_refusals(self):
        for old, new in (('type = "int"\ndefault = "1"\nmin = 0', 'type = "bool"\ndefault = "1"\nmin = 0'),
                         ("min = 0\nmax = 2", "min = 1\nmax = 2"),
                         ("was_bool = true", 'was_bool = "yes"')):
            with self.subTest(new=new), self.assertRaises(table.TableError) as e:
                self.assertIn(old, LEVEL)
                table.load(TABLE + LEVEL.replace(old, new, 1))
            self.assertIn("was_bool = true is for an int", str(e.exception))


PRESET = """
[[option]]
key = "detail"
env = "MTF_DETAIL"
type = "str"
default = "mid"
help = "a level of detail"

[[option]]
key = "filter"
env = "MTF_FILTER"
type = "bool"
default = "1"
min = 0
max = 1
help = "a switch"

[[row]]
id = "quality"
page = "main"
section = "quality"
kind = "preset"
levels = [{ name = "low", set = { detail = "low", filter = "0" } },
          { name = "normal", set = { detail = "mid", filter = "1" } },
          { name = "high", set = { detail = "high", filter = "1" } }]

[[row]]
setting = "detail"
page = "main"
section = "quality"
kind = "choice"
applies = "restart"
choices = [{ value = "low" }, { value = "mid" }, { value = "high" }]
under = "quality"

[[row]]
setting = "filter"
page = "main"
section = "quality"
kind = "toggle"
applies = "live"
under = "quality"
"""


def with_preset(preset: str = PRESET) -> str:
    """TABLE with a section quality on its main tab, after top, holding the preset's rows."""
    return TABLE.replace('sections = ["top"]', 'sections = ["top", "quality"]', 1) + preset


class PresetTests(unittest.TestCase):
    """A preset row (docs/dev/reference/settings.md#presets): checked against the rows under it, written into the C
    table, the player's page and the launcher."""

    def test_loads(self):
        t = table.load(with_preset())
        q = next(r for r in t.rows if r.id == "quality")
        self.assertEqual((q.kind, q.applies, q.members), ("preset", "restart", ["detail", "filter"]))
        self.assertEqual([lv.name for lv in q.levels], ["low", "normal", "high"])
        self.assertEqual(q.levels[0].values, {"detail": "low", "filter": "0"})
        self.assertTrue(q.launcher)
        keys = table.text_keys(t)
        for k in ("setting.quality.choice.high", "setting.quality.choice.high.help", "setting.quality.choice.custom",
                  "setting.quality.choice.custom.help"):
            self.assertIn(k, keys)

    def test_refusals(self):
        for old, new, why in (
            ('filter = "0" } },', 'filter = "0", speed = "3" } },', "sets speed, which is not a row under it"),
            ('detail = "high"', 'detail = "top"', "gives detail 'top': not one of its choices"),
            ('detail = "high", filter = "1"', 'detail = "mid", filter = "1"', "the same values as another level"),
            ('{ detail = "low", filter = "0" }', '{ detail = "low" }', "does not set the same rows"),
            ('{ detail = "mid", filter = "1" }', '{ detail = "mid", filter = "0" }', "no level is every row's default"),
            ('name = "normal"', 'name = "custom"', "is custom"),
            ('kind = "toggle"\napplies = "live"\nunder = "quality"', 'kind = "toggle"\napplies = "live"',
             "does not set the same rows"),
            ('under = "quality"\n\n[[row]]', 'under = "detail"\n\n[[row]]', "which is not a preset row"),
            ('kind = "preset"', 'kind = "preset"\napplies = "live"', "a row without a value has no applies"),
        ):
            with self.subTest(why=why), self.assertRaises(table.TableError) as e:
                self.assertIn(old, PRESET)
                table.load(with_preset(PRESET.replace(old, new, 1)))
            self.assertIn(why, str(e.exception))
        filter_under = 'kind = "toggle"\napplies = "live"\nunder = "quality"'
        one = PRESET.replace(filter_under, 'kind = "toggle"\napplies = "live"')
        one = one.replace(', filter = "0"', "").replace(', filter = "1"', "")
        with self.assertRaises(table.TableError) as e:
            table.load(with_preset(one))
        self.assertIn("a preset sets two rows or more", str(e.exception))

    def test_outputs(self):
        t = table.load(with_preset())
        en = strings_for(t)
        c = emit.c_source(t)
        self.assertIn("static const int MEMBERS_quality[] = {", c)
        self.assertIn('static const char *const LEVEL_quality_low[] = {"low", "0"};', c)
        self.assertIn('{"high", "setting.quality.choice.high", "setting.quality.choice.high.help", '
                      'LEVEL_quality_high}', c)
        self.assertIn(".kind = CFG_KIND_PRESET", c)
        self.assertIn(".preset = &PRESET_quality", c)
        self.assertIn("CFG_ROW_UNDER", c)
        page = " ".join(emit.user_page(t, en).split())
        self.assertIn("Default: text of setting.quality.choice.normal.", page)
        self.assertIn("Not kept in `settings.toml`", page)
        self.assertIn("| Level | text of setting.detail.label | text of setting.filter.label |", page)
        self.assertIn("| text of setting.quality.choice.low | text of setting.detail.choice.low | text of value.off |",
                      page)
        doc = emit.launcher(t, en, None)
        entry = next(e for e in doc["settings"] if e["id"] == "quality")
        self.assertEqual(entry["defaults"], {"detail": '"mid"', "filter": "true"})
        self.assertEqual(entry["choices"][0], {"label": "text of setting.quality.choice.low",
                                               "set": {"detail": '"low"', "filter": "false"}})
        self.assertEqual(len(entry["choices"]), 3)
        self.assertEqual(gen.check_strings(t, {"en": en, "pt-BR": dict(en)}), [])


class StringsAndHooksTests(unittest.TestCase):
    def setUp(self):
        self.t = table.load(TABLE)
        self.en = strings_for(self.t)

    def test_complete(self):
        self.assertEqual(gen.check_strings(self.t, {"en": self.en, "pt-BR": dict(self.en)}), [])

    def test_problems(self):
        pt = dict(self.en)
        del pt["setting.mode.label"]
        pt["ui.back"] = "Voltar"                 # a menu text of its own: allowed, but in both files
        pt["stray"] = "x"                        # named by nothing
        pt["value.on"] = "Ligado {n}"            # a placeholder the English has not
        errors = "\n".join(gen.check_strings(self.t, {"en": self.en, "pt-BR": pt}))
        self.assertIn("pt-BR.json: no text for setting.mode.label", errors)
        self.assertIn("ui.back: in en.json or pt-BR.json only", errors)
        self.assertIn("pt-BR.json: stray is named by no row", errors)
        self.assertIn("value.on: the placeholders differ", errors)

    def test_launcher_texts(self):
        # the launcher's own texts (launcher/core/src/texts.rs): no row names them, allowed in both files only
        both = {**self.en, "launcher.title": "MTF Recomp"}
        self.assertEqual(gen.check_strings(self.t, {"en": both, "pt-BR": dict(both)}), [])
        errors = "\n".join(gen.check_strings(self.t, {"en": self.en, "pt-BR": both}))
        self.assertIn("launcher.title: in en.json or pt-BR.json only", errors)
        empty = {**self.en, "launcher.title": ""}
        self.assertTrue(gen.check_strings(self.t, {"en": empty, "pt-BR": dict(empty)}))

    def test_the_menu_header_leaves_out_the_launchers_texts(self):
        two = [langs.Language("en", "English", "standard", ("en-US", "en-GB"), ()),
               langs.Language("zh-Hant", "繁體中文", "tc", ("zh-TW",), ("zh-HK",))]
        text = strings_c.header({"en": {"ui.back": "Back", "launcher.title": "MTF Recomp"},
                                 "zh-Hant": {"ui.back": "返回", "launcher.title": "MTF Recomp"}}, two)
        self.assertIn("ui.back", text)
        self.assertNotIn("launcher.", text)
        self.assertIn('UI_LANG_CODES[UI_NLANGS] = {"en", "zh-Hant"}', text)
        self.assertIn("UI_LANG_FACES[UI_NLANGS] = {UI_FACE_STANDARD, UI_FACE_TC}", text)
        self.assertIn('{"en-GB", 0},\n    {"zh-TW", 1},', text)   # the console codes auto follows
        self.assertIn("#define UI_NCONSOLE 3", text)

    def test_language_names_alike(self):
        en = {**self.en, "language.ja": "日本語"}
        pt = {**self.en, "language.ja": "Japonês"}
        errors = gen.check_strings(self.t, {"en": en, "pt-BR": pt})
        self.assertTrue(any("own name is the same" in e for e in errors))

    def test_hooks(self):
        self.assertEqual(gen.check_hooks(self.t, HOOKS), [])
        errors = gen.check_hooks(self.t, HOOKS.replace("CFG_CAP_GAMEPAD", "CFG_CAP_MOUSE"))
        self.assertEqual(len(errors), 1)
        self.assertIn("capability", errors[0])


class OutputTests(unittest.TestCase):
    def setUp(self):
        self.t = table.load(TABLE)
        self.en = strings_for(self.t)

    def test_c_source(self):
        c = emit.c_source(self.t)
        self.assertIn('{"dir", "MTF_DIR", CFG_STR, "@build/x", 0, 0,', c)
        self.assertIn('-1, 0, "{data}/x"},', c)     # the installed default, last (CfgOption.installed)
        self.assertIn('0, 0, NULL},', c)            # none: the default holds in an installation too
        self.assertIn(".flags = CFG_ROW_LAUNCHER | CFG_ROW_ADVANCED", c)
        self.assertIn(".flags = CFG_ROW_NO_RESTORE", c)
        self.assertIn(".list = CFG_LIST_CONTROLLERS", c)
        self.assertIn('{CFG_RULE_SETTING, 1 /* mode */, VALUES_loud_0, 1, 0, 0}', c)
        self.assertIn('{"adv", "page.adv", "page.adv.notice", CFG_PAGE_TAB}', c)
        self.assertIn('{"", NULL, 2 /* sub */}', c)
        self.assertEqual(emit.c_str('say "hi" \\ there'), '"say \\"hi\\" \\\\ there"')

    def test_launcher(self):
        doc = emit.launcher(self.t, self.en, {"format": 1, "start": {"program": ["x"]}})
        self.assertEqual(doc["start"], {"program": ["x"]})   # what the table does not make is kept
        self.assertEqual(doc["config"][0]["file"][0]["path"], "{data}/config/settings.toml")
        by_id = {s["id"]: s for s in doc["settings"]}
        self.assertEqual(sorted(by_id), ["loud", "mode"])   # the slider is not a choice; who is on a page
        self.assertEqual(by_id["loud"]["choices"][0]["set"], {"loud": "true"})
        self.assertEqual(by_id["loud"]["defaults"], {"loud": "true"})
        self.assertEqual(by_id["loud"]["when"], {"mode": '"b"'})
        self.assertTrue(by_id["loud"]["advanced"])
        self.assertEqual(by_id["mode"]["choices"][1]["set"], {"mode": '"b"'})
        self.assertEqual(doc["groups"], [{"id": "text of page.adv", "advanced": True}])

    def test_user_page(self):
        page = emit.user_page(self.t, self.en)
        self.assertIn("## text of page.adv\n\n> text of page.adv.notice", page)
        flat = " ".join(page.split())
        self.assertIn("Takes effect at once.", flat)
        self.assertIn("Takes effect the next time the game starts.", flat)
        self.assertIn("Shown when: text of setting.mode.label is text of setting.mode.choice.bee.", flat)
        self.assertTrue(all(len(line) <= 120 for line in page.splitlines() if not line.startswith(("|", "<!--"))))


LIST = ("code\tname\tface\tconsole\tdesktop\n"
        "en\tEnglish\tstandard\ten-US en-GB\t\n"
        "pt-BR\tPortuguês (Brasil)\tstandard\tpt pt-BR\tpt\n")
CONSOLE = ('static const char *const CODES[SETTINGS_LANGUAGE_COUNT] = {\n'
           '    "ja", "en-US", "pt", "en-GB", "pt-BR",\n};\n')


class LanguageListTests(unittest.TestCase):
    """menu_languages.py: assets/strings/languages.tsv read and checked against the files and the console's codes."""

    def repo(self, tmp: str, rows: str, files=("en", "pt-BR")) -> Path:
        root = Path(tmp)
        (root / "assets/strings").mkdir(parents=True, exist_ok=True)
        (root / "runtime/sdk/services").mkdir(parents=True, exist_ok=True)
        (root / "runtime/sdk/services/system_settings.c").write_text(CONSOLE, encoding="utf-8")
        (root / "assets/strings/languages.tsv").write_text(rows, encoding="utf-8")
        for f in files:
            (root / f"assets/strings/{f}.json").write_text('{"ui.back": "x"}', encoding="utf-8")
        return root

    def problems(self, rows: str, files=("en", "pt-BR")) -> str:
        with tempfile.TemporaryDirectory() as tmp, self.assertRaises(langs.LanguageError) as e:
            langs.load(self.repo(tmp, rows, files))
        return str(e.exception)

    def test_loads(self):
        with tempfile.TemporaryDirectory() as tmp:
            got = langs.load(self.repo(tmp, LIST))
        self.assertEqual([x.code for x in got], ["en", "pt-BR"])
        self.assertEqual(got[1], langs.Language("pt-BR", "Português (Brasil)", "standard", ("pt", "pt-BR"), ("pt",)))
        self.assertEqual(got[1].key, "language.pt-BR")
        self.assertEqual(langs.console_codes(ROOT)[:3], ["ja", "en-US", "fr"])   # nn::settings::Language order

    def test_refusals(self):
        self.assertIn("is listed twice", self.problems(LIST + "pt-BR\tP\tstandard\t\t\n"))
        self.assertIn("not a language tag", self.problems(LIST + "Klingon\tK\tstandard\t\t\n"))
        self.assertIn("face 'arabic'", self.problems(LIST.replace("standard\tpt", "arabic\tpt")))
        self.assertIn("'fr' is not a language code of the console", self.problems(LIST.replace("pt pt-BR", "fr")))
        self.assertIn("the console's en-GB already picks en", self.problems(LIST.replace("pt pt-BR", "en-GB")))
        self.assertIn("the desktop tag pt already picks pt-BR", self.problems(LIST + "ja\tJ\tstandard\t\tpt\n",
                                                                             ("en", "pt-BR", "ja")))
        self.assertIn("is the code", self.problems(LIST.replace("pt\n", "pt-BR\n")))
        self.assertIn("ja.json does not exist", self.problems(LIST + "ja\t日本語\tstandard\tja\t\n"))
        self.assertIn("es.json: no row", self.problems(LIST, ("en", "pt-BR", "es")))
        self.assertIn("English (en) is the first", self.problems(LIST.replace("en\tEnglish", "en-US\tEnglish"),
                                                                 ("en-US", "pt-BR")))
        self.assertIn("the columns are", self.problems(LIST.replace("desktop", "aliases")))
        self.assertIn("no own name", self.problems(LIST.replace("English", " ")))

    def test_own_names(self):
        two = [langs.Language("en", "English", "standard", (), ()), langs.Language("ja", "日本語", "standard", (), ())]
        named = langs.with_names({"en": {"ui.back": "Back"}, "ja": {"language.ja": "日本語"}}, two)
        self.assertEqual(named["en"], {"ui.back": "Back", "language.en": "English", "language.ja": "日本語"})
        with self.assertRaises(langs.LanguageError) as e:
            langs.with_names({"en": {"language.ja": "Japanese"}}, two)
        self.assertIn("not the own name '日本語'", str(e.exception))

    def test_launcher_table(self):
        long = langs.Language("zh-Hans", "简体中文", "sc", (), ("zh", "zh-CN", "zh-SG", "zh-MY"))
        rust = langs.rust_source([langs.Language("en", "English", "standard", (), ()), long])
        one = '    Language { code: "en", desktop: &[], json: include_str!(concat!(env!("OUT_DIR"), "/en.json")) },'
        self.assertIn(one, rust)
        self.assertIn('    Language {\n        code: "zh-Hans",\n        desktop: &["zh", "zh-CN", "zh-SG", "zh-MY"],',
                      rust)   # longer than 120 columns: cargo fmt's form

    def test_what_a_file_lacks(self):
        strings = {"en": {"a": "One", "b": "Two \"2\"", "c": "Three"}, "fr": {"a": "Un", "c": "Trois", "z": "Zut"},
                   "de": {"a": "Eins", "b": "Zwei", "c": "Drei"}}
        lines, differ = todo.todo(strings, ["fr", "de"])
        self.assertEqual(differ, 1)
        self.assertEqual(lines, ["fr: 1 to translate, 1 not in en.json", '  "b": "Two \\"2\\"",', "  remove z",
                                 "de: up to date (3 texts)"])
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()) as out:
            root = self.repo(tmp, LIST)
            self.assertEqual(todo.main(["--root", str(root)]), 0)
            (root / "assets/strings/pt-BR.json").write_text("{}", encoding="utf-8")
            self.assertEqual(todo.main(["--root", str(root), "pt-BR"]), 1)
            self.assertEqual(todo.main(["--root", str(root), "xx"]), 2)
        self.assertIn('pt-BR: 1 to translate, 0 not in en.json\n  "ui.back": "x",', out.getvalue())

    def test_the_language_row(self):
        row = 'setting = "mode"\npage = "main"\nsection = "top"\nkind = "choice"\napplies = "restart"\n'
        text = TABLE.replace(row + 'choices = [{ value = "a" }, { value = "b", name = "bee" }]',
                             row + 'choice_help = "x.help"\nchoices = [{ value = "a" }]\nlanguages = true')
        t = table.load(text, ["b", "pt-BR"])
        mode = t.rows[0]
        self.assertEqual([(c.value, c.label, c.help) for c in mode.choices],
                         [("a", "setting.mode.choice.a", "setting.mode.choice.a.help"),
                          ("b", "language.b", "x.help"), ("pt-BR", "language.pt-BR", "x.help")])
        with self.assertRaises(table.TableError) as e:
            table.load(text)
        self.assertIn("no list of them was given", str(e.exception))
        with self.assertRaises(table.TableError) as e:
            table.load(text.replace('choice_help = "x.help"\n', ""), ["b"])
        self.assertIn("is for a choice row with a choice_help", str(e.exception))


def run_gen(*args: str) -> int:
    with contextlib.redirect_stdout(io.StringIO()):
        return gen.main(list(args))


class RepositoryTests(unittest.TestCase):
    def test_write_then_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "runtime/core/base").mkdir(parents=True)
            (root / "runtime/core/base/cfg_table.toml").write_text(TABLE, encoding="utf-8")
            (root / "runtime/core/base/cfg_hooks.h").write_text(HOOKS, encoding="utf-8")
            (root / "assets/strings").mkdir(parents=True)
            (root / "assets/strings/languages.tsv").write_text(LIST, encoding="utf-8")
            (root / "runtime/sdk/services").mkdir(parents=True)
            (root / "runtime/sdk/services/system_settings.c").write_text(CONSOLE, encoding="utf-8")
            en = strings_for(table.load(TABLE))
            for lang in ("en", "pt-BR"):
                (root / f"assets/strings/{lang}.json").write_text(json.dumps(en), encoding="utf-8")
            self.assertEqual(run_gen("--check", "--root", str(root)), 1)   # nothing written yet
            self.assertEqual(run_gen("--root", str(root)), 0)
            self.assertEqual(run_gen("--check", "--root", str(root)), 0)
            self.assertTrue((root / "recomplauncher.json").exists() and (root / "docs/user/settings.md").exists())
            self.assertIn('code: "pt-BR", desktop: &["pt"]', (root / langs.RUST_OUT).read_text(encoding="utf-8"))
            src = root / "runtime/core/base/cfg_table.toml"
            src.write_text(TABLE.replace('help = "a number"', 'help = "a count"'), encoding="utf-8")
            self.assertEqual(run_gen("--check", "--root", str(root)), 1)   # the C table is stale

    def test_low_latency_rows(self):
        # the Latency section of Display: off by default, Boost offered only where a provider has it
        t = table.load((ROOT / "runtime/core/base/cfg_table.toml").read_text(encoding="utf-8"),
                       [x.code for x in langs.load(ROOT)])
        self.assertEqual(t.option("low-latency").default, "off")
        self.assertEqual(t.option("low-latency-boost").default, "0")
        rows = {r.setting: r for r in t.rows}
        for name in ("low-latency", "low-latency-boost"):
            self.assertEqual((rows[name].page, rows[name].section, rows[name].applies), ("display", "latency", "live"))
        self.assertEqual([c.value for c in rows["low-latency"].choices], ["off", "auto"])
        active, supported = rows["low-latency-boost"].rules
        self.assertEqual((active.setting, active.values), ("low-latency", ["auto"]))
        self.assertEqual(supported.capability, "reflex-boost")

    def test_real_table(self):
        made, errors = gen.outputs(ROOT)
        self.assertEqual(errors, [])
        for rel, text in made.items():
            self.assertEqual((ROOT / rel).read_text(encoding="utf-8"), text, f"{rel}: run tools/settings/gen.py")


if __name__ == "__main__":
    unittest.main()
