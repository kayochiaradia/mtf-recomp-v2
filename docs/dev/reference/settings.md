# Settings: the table, settings.toml and the menu's interface

## What it is

Every option of the runtime comes from one declarative table, `runtime/core/base/cfg_table.toml`: the command line's
`--key`, the environment's `MTF_...` variable, the default (what the console does, or the measured better PC way where
AGENTS.md's "PC first" allows it), the check, the `--help` line.
Options with a **row** are the player's settings. A player setting is:

- saved in `settings.toml`;
- shown by the in-game menu (plano-7 M3) through the interface of `cfg_menu.h`;
- described for players in `docs/user/settings.md`;
- offered by the RecompLauncher through `recomplauncher.json`.

Those last two files and the C table the runtime is built with (`cfg_table.c`) are generated from the TOML file by
`tools/settings/gen.py`. Options without a row (traces, dumps, folders, test switches) stay command-line and
environment only. Decision `0013-settings-table-as-data.md` says why the table is data and not C.

## How it works

### The table

`cfg_table.toml` holds five kinds of entries; the generator refuses a table that breaks a rule below and names every
error at once.

| Entry | Fields | Rules |
|---|---|---|
| `[[capability]]` | `name`, `owner` | a fact of this PC a row's visibility can depend on; same names and order as `CfgCapability` in `cfg_hooks.h` |
| `[[list]]` | `name`, `owner` | values only this PC knows (its GPUs, its controllers), offered after a row's own choices; same as `CfgList` |
| `[[page]]` | `id`, `tab`, `notice`, `advanced`, `sections` | the tabs in order, then the pages links open. `notice`: a warning shown at the page's top (text `page.<id>.notice`). `advanced`: every row of the page is advanced; advanced tabs come after the others. A section no row uses is refused; a page that is not a tab must be opened by a link |
| `[[option]]` | `key`, `env`, `type` (`int`, `bool`, `str`), `default`, `min`, `max`, `help`, `was_bool`, `installed` | the runtime's options, in `--help` order. A default starting with `@` is a path under the project folder. `was_bool = true`: an `int` that was a `bool` ([old types](#old-types)). `installed`: the default in an installation, with `{data}` (where it writes) and `{program}` (the program's folder) as its only folders; required with a `@` default, refused on a player setting (a setting has one default everywhere), checked as the type's value (`install-folders.md#the-defaults`) |
| `[[row]]` | `setting` or `id`, `page`, `section`, `kind`, `applies`, `choices`, `choice_help`, `list`, `lo`, `hi`, `step`, `unit`, `opens`, `visible`, `launcher`, `restore`, `levels`, `under` | one row of the menu, in menu order within its section (file order). Below |

A row:

- `kind`: `toggle` (a bool; its choices are on and off), `choice` (`choices = [{ value, name?, label?, help?,
  capability? }]`, a `list` after them; `capability`: [values a PC may lack](#values-a-pc-may-lack)), `slider` (an int from `lo` to `hi` in steps of `step`, with a `unit` text), `button`, or `link`
  (`opens` a page; with a `setting`, the page edits that setting, as the keys page edits `keyboard-map`), or `preset`
  (an `id` with `levels` that set the rows `under` it: `#presets`).
- `applies`: `live` or `restart`, required for a row with a setting. A row says `live` only when its owner module
  registers an applier that changes the module's behaviour at once (below); the self-tests refuse to start otherwise.
- `visible`: a list of rules, all of which must hold: `{ setting = "x", is = [...] }`, `{ setting = "x", is_not = [...] }`
  (another player setting's value) or `{ capability = "name" }` (a fact of this PC, answered by its owner module's hook).
  There is no other way to hide a row: no test of a vendor or a device in the code.
- `launcher` (default: a setting on a tab that is not a slider): the row is in `recomplauncher.json`. Its visibility
  must then be one `is` rule on another launcher setting (the launcher's `when`); capability rules are left out there.
- `restore = false`: "restore defaults" of all rows or of the row's page leaves it alone (who plays with which
  controller); restoring the row itself still does.
- A choice row's default must be one of its choices. Without a `list` its choices are the only values the file and
  the menu accept (the row is strict); with one, any value the type accepts, and the owner module's check decides.

The C side (`cfg_table.h`) holds the same in arrays: `CfgOption`, `CfgRow` (flags `CFG_ROW_STRICT`,
`CFG_ROW_NO_RESTORE`, `CFG_ROW_LAUNCHER`, `CFG_ROW_ADVANCED`), `CfgPage` (`CFG_PAGE_TAB`, its notice key), `CfgSection`.
Adding a setting later (the FPS counter of plano-7 M4) is an `[[option]]`, a `[[row]]`, its section in its page's list
and its texts: nothing else in the table changes.

### Text keys

Rows hold no text: the menu, the player page and the launcher take every text from `assets/strings/<language>.json`,
by keys that follow from the ids.

| Key | Text |
|---|---|
| `page.<id>`, `page.<id>.notice` | a page's title; its notice |
| `section.<page>.<id>` | a section's title (none for the section `""`) |
| `setting.<row>.label`, `setting.<row>.help` | a row's name and its explanation: what it does, what the default is (what the console does), when someone would change it |
| `setting.<row>.choice.<name>`, `...<name>.help` | a choice's name and explanation; `<name>` is the choice's `name` or its value |
| a choice's own `label` | shared texts: `value.on` / `value.off` for toggles, `player.choice.*` for the four players, `language.<code>` (each language's own name, the same in every file; a menu language's comes from [the list](#languages)) with the row's `choice_help` |
| `setting.<row>.value.default`, `...value.changed` | a link's value: unchanged, or changed (the keyboard's keys) |
| `capability.<name>` | the capability as a condition, in lower case, for "Shown when" |
| `ui.*` | the menu's own texts (M3): allowed in the files, required in both |

The generator refuses a key named by the table that a language file lacks, a key no row names (other than `ui.*`), a
key only some files have, placeholders (`{n}`) that differ between the files, and a language's own name that differs
between them. The files are the languages of [the list](#languages), English first.

### Languages

`assets/strings/languages.tsv` is the one list of the menu's languages: the generator, the runtime, the menu-language
row and the launcher take them from it, in its order, so adding a language is its file and its row. Its columns
(tab-separated, a header line):

| Column | Meaning | Read by |
|---|---|---|
| `code` | the file, `assets/strings/<code>.json`, and the `menu-language` value: a BCP 47 tag (`fr`, `pt-BR`, `es-419`, `zh-Hant`) | everything |
| `name` | the language's own name ("Deutsch", "日本語"), its choice in the menu-language row (`language.<code>`, added to every file's texts; a file that has the key, as the console-language row names some, must have this name) | the generator, `strings_c.py` |
| `face` | the menu's text font it looks in first for a CJK character: `standard` (Latin, Greek, Cyrillic, Japanese), `sc`, `tc` or `ko` (`ui.md#text`) | `strings_c.py`, `ui_fonts_prefer` |
| `console` | the console's language codes (`services.md#system-settings`) for which `menu-language = auto` picks it; each code at most once, a code no row names is English | `strings_c.py`, `ui_strings_language` |
| `desktop` | other system language tags than the code for which the launcher picks it (below) | the launcher (`launcher/core/src/languages.rs`, written by the generator) |

`menu_languages.py` refuses the list (every problem at once) when a code is not a language tag or is listed twice,
a name is empty, a face is not one of the four, a console code is not the console's (`system_settings.c`'s `CODES`)
or picks two languages, a desktop tag picks two, a row has no file or a file no row, or English is not first. The
menu-language row says `languages = true` in the table: its choices are `auto` and then one per language, labelled
by its own name and explained by the row's `choice_help`.

Choices that follow from the list:

- `auto` follows the console's language, as the game does: `pt` and `pt-BR` pick Brazilian Portuguese, `es` Spanish
  of Spain and `es-419` Latin American Spanish, `zh-CN` / `zh-Hans` and `zh-TW` / `zh-Hant` the two Chinese, `fr-CA`
  French; the console has no Polish, so `auto` never picks it (a player chooses it).
- The launcher follows the system's language (`launcher.md#messages`): the first tag of the user's list some row
  answers for, trying the whole tag (`zh-Hant-TW`), then without its last subtags down to language and one subtag
  (`zh-Hant`), then the language's `xx-*` row (`es-MX` is `es-419`), then the language alone (`pt-PT` is `pt-BR`,
  `es` is `es-ES`); none: English. Unlike `auto`, a Polish system gets Polish.
- The font: Japanese uses the standard font's kanji (Noto Sans CJK JP's), the two Chinese their own font first
  (Simplified, Traditional) and Korean the Korean font, so a character is drawn in its language's form.

The self-test `ui-glyphs` proves the fonts: every character of every language's texts, and its capital, is drawn by a
font of the shipped set with the menu in that language, and a CJK character by the language's own first font (so a
Japanese kanji outside the standard font's repertoire, or a Traditional character outside Big5, fails). A language
whose characters the set does not cover is not added to the list until its font is in the set (`fonts.md`).

Each language file holds `en.json`'s keys in its order. A pass after `en.json` changes:
`uv run python tools/settings/strings_todo.py [code ...]` lists, per language, the keys it lacks with their English
text (lines to paste and translate in place) and the keys it has that `en.json` does not; it exits 1 while any differ.
A text whose English changed under the same key is not listed: `git log -p assets/strings/en.json` shows those. The
terms each language uses are in `assets/strings/glossary.md`, so a later pass stays consistent.

### Appliers and capabilities

What a module that owns a player setting gives the settings (`cfg_hooks.h`), registered on the run's store:

- **An applier** (`cfg_watch`, Observer): called with the new value when the run's value changes (the menu, restore
  defaults, a value the settings file brings, a module's correction through `cfg_set`), never for a set that leaves
  it as it was. The module keeps its own copy of the value and reads that copy: no module reads a setting on every
  frame to notice a change. Today: `vibration` (npad's copy, read by `hid_npad_vibrate`; HD rumble's, `pad_hd.c`),
  `hd-rumble` (HD rumble's copy, read each round of the gamepads thread), `rumble-strength` (plain rumble's copy,
  `rumble.c`, read at each of its rounds), `hit-vibration*` and `hit-triggers` (`hit_vibration.c`, `hit_triggers.c`)
  and `ipc-yield` (the kernel's copy, read once per IPC request).
- **A check** (`cfg_check_provide`): the owner's own reading of a value the menu or the file gives, for what the
  table cannot say. `cfg_next` gives another setting as the next start will have it. Today: `player1`..`player4`
  (a value input reads as a player's choice, and not a controller another player already names: two players naming
  one controller make the start refuse to begin, exit code 2) and `keyboard-map` (the keys parse).
- **A capability** (`cfg_capability_provide`) and **a list** (`cfg_list_provide`): answered when the menu asks. One
  nobody provides counts as absent, and the row it hides stays hidden, saying why (`CFG_HIDDEN_CAPABILITY`).

`main.c` calls `input_settings()` and `kern_ipc_settings()` before reading the settings file, so the file's values
are checked and reach the modules' copies. A row marked `live` whose setting has no applier is a bug:
`cfg_menu_live_unwatched` lists such rows, and the self-tests count each as a failure before running.

The capabilities `dlss`, `fsr`, `xess` and `upscale-auto` are provided by the Vulkan back end (`vk_upscale.c`, `vk_upscale_settings`, right
after the device is made): each answers its engine's own probe, so it is absent while the probe runs and when the
engine cannot run here (`vk-backend.md#the-upscaler-row`). `hit-vibration` is `match_events.c`'s (the generated code calls the match's step
hook) and `dualsense` `hit_triggers.c`'s (a DualSense is connected). Hooks M2 and M3 still need (none is provided yet; their rows
say so):

| Hook | Owner | Call site |
|---|---|---|
| `CFG_CAP_SEVERAL_GPUS`, `CFG_LIST_GPUS` | `runtime/gfx/vk` | after the device survey (`vk_ctx.c`, `pick`), before the menu opens |
| `CFG_CAP_GAMEPAD`, `CFG_LIST_CONTROLLERS` | `runtime/input` | the controller table (`pad_sdl.c`), as gamepads connect and leave |
| `CFG_CAP_HD_RUMBLE` | `runtime/input` | where RenHDrum is loaded (`pad_sdl.c` `load_renhdrum`) |

### The file format

`settings.toml` is read by a hand-written reader of a subset of TOML 1.0 (`cfg_file.c`): the file holds a few dozen
`key = value` lines, and the subset is all the menu or the RecompLauncher writes.

- In the subset: bare keys (letters, digits, `-`, `_`) and quoted keys; basic strings with the escapes `\b \t \n \f
  \r \" \\ \uXXXX \UXXXXXXXX`; literal strings (`'...'`); decimal integers with a sign and `_` between digits (no
  leading zero, no overflow); `true` and `false`; one level of `[table]` headers; `#` comments, also after a value;
  blank lines; a UTF-8 byte-order mark; LF or CRLF.
- Not in the subset, reported line by line and never guessed at: floats, dates and times, hexadecimal, octal and
  binary integers, arrays, inline tables, dotted keys, `[[arrays of tables]]`, multi-line strings, text after a value,
  a NUL byte.

The settings are top-level keys named as the options (`present-mode = "fifo"`): moving a row to another tab never
changes its key. Values: a `bool` option takes `true` or `false`, an `int` a whole number, a `str` a quoted string.

### Values the file and the menu accept

The file and the menu are strict: true or false; a whole number in base 10 within the option's range and, for a
slider, on its steps; a string that is not empty and, for a strict row, one of its choices. Then the owner module's
checks, if it registered any. The command line and the environment keep their checks from before the settings file
(any base `strtoll` reads, the range, a string not empty), so no existing invocation changes meaning.

### Precedence

Highest first: the command line, the environment, the settings file, the table's default (ARCHITECTURE.md section
7). Each value remembers where it came from (`command line`, `MTF_...`, `settings.toml:12`, `menu`, `default`), and
the log's `cfg:` lines at the start say it for every option. A bad value in any source warns, with the file and line
for the file, and the source below is used. When reading the file:

- a key that is not an option, a key under a `[table]`, a line outside the subset, and an option without a row (a
  command-line option) are not used and are kept in the file as written, each warned about once;
- a bad value of a player setting is not used and is dropped when the file is next written;
- a key given twice: the last one is used, with a warning;
- the owner modules' checks run in the table's order, each against the values before it: of two players naming one
  controller the second is refused, so the start that follows is not refused;
- a file larger than 1 MiB, one that cannot be read, or a folder in its place: the defaults are used and the file is
  never written in that run.

### Old names

An option that replaced another keeps the old one working, as an `[[alias]]` of the table: its key, variable and type,
the option it now sets (`to`) and how each old value maps to a new one (`values`; a `bool` alias maps both `0` and
`1`). `vsync` (`MTF_VSYNC`, bool) is the old name of `present-mode`: `1` (V-Sync on, the old default) is read as
`fifo`, `0` (off, which gave mailbox where the driver had it) as `mailbox`. `game-scene-scale`
(`MTF_GAME_SCENE_SCALE`, bool, "Original scene scale") is the old name of `scene-scale` (plano-23 stage 3a): `1` is
`game`, `0` is `100` (the new default, so an old `game-scene-scale = false` line leaves the file at the next save;
`vi.md#native-render-resolution`). An old name works:

- on the command line (`--vsync 0`, `--vsync=0`, a bare `--vsync` as `1`) and in the environment, one layer each as the
  new name, which wins when both are given; the log says it: `cfg: vsync=0 from command line is the old name of
  present-mode: read as present-mode = mailbox (give --present-mode instead)`;
- in `settings.toml`: a `vsync = false` line sets `present-mode` unless the file names `present-mode` itself; the line
  is not kept, so the next save writes `present-mode` (or nothing, when the value is the default);
- `--help` lists it ("old name of --present-mode"). A value the alias does not map warns and is not used.

The generator checks an alias (its key and variable unused by any option or alias, its target an option, each new
value valid for the target and, for a strict row, one of its choices) and lists the old names on the players' page.

### Old types

An option that keeps its name but goes from on and off to a number, its old values meaning the same numbers, says
`was_bool = true` in the table (`CfgOption.was_bool`). The generator accepts it only on an `int` whose range holds 0
and 1. Today: `vk-pools-lazy` (0, 1 and 2 since 2026-12-11; it was a bool; its default went from 1 to 2 the same day, `vk-memory.md#lazy-import`). Such an option:

- in `settings.toml`: an earlier version's `true` reads as `1` and `false` as `0`, with a `cfg:` line in the log; the
  next save writes the number (`cfg_store.c`, `on_entry`). A string stays refused, as for any `int`;
- on the command line: a bare `--key` is `1`, as it was; a following whole number is its value (`--key 2`); another
  word is left for the next option (`cfg_word_is_value`, shared by the store and `cfg_option_words`). The environment
  takes a number, as `0` and `1` were before;
- on the players' page: the row says what the old `true` and `false` read as.

An alias cannot do this: its key must differ from every option's.

### Where the file is

`<config-dir>/settings.toml`. `config-dir` (`MTF_CONFIG_DIR`) defaults to `build/config` in the project folder, and
to `<data>/config` in an installation (`install-folders.md`: the installation's folder, or `RECOMPLAUNCHER_DATA` when
it is set). In a checkout, when `config-dir` is at its default and `RECOMPLAUNCHER_DATA` is set, the file is
`<RECOMPLAUNCHER_DATA>/config/settings.toml` too: the file the launcher's `config` entry names (`{data}/config/...`).
The self-tests never read it: their stores are their own.

### Changing a setting

`cfg_menu_set` checks the value, then the store saves it (`cfg_store_choose`):

- the player's value goes in the file's layer and the file is written at once, unless nothing changed;
- a `live` row's run value changes at once and its appliers are called;
- a `restart` row's run value stays; the row shows the chosen value with `pending_restart` until the next start,
  and `cfg_menu_restart_list` lists it. When the command line or the environment holds the run's value, the choice is
  saved for a start without them and nothing is said to wait;
- a value equal to the default is removed from the file, not written.

### Saving

The file is rewritten whole on each change, atomically (`plat_file_replace` after `plat_mkdir_p`): a header comment,
then the player's changed settings in the table's order, then the kept top-level lines, then each kept `[table]` with
its lines. Comments are not kept. Only player settings changed from their defaults are written; a value from the
command line or the environment is never written. A write that fails is said in the log and in the menu's note
(`cfg_store_unsaved`, `ui.note.unsaved`), and the change holds for the run.

### The menu's interface

`cfg_menu.h`, on a store (`cfg_main()` for the run's), testable without a GPU:

- `cfg_menu_tabs`, `cfg_menu_page_sections`, `cfg_menu_section_rows`, `cfg_menu_row`, `cfg_menu_page`: the pages,
  sections and rows in menu order.
- `cfg_menu_row_state`: the value shown and its text key, shown or hidden and why (the rule and the setting or
  capability), `pending_restart`, `at_default`, where the run's value came from.
- `cfg_menu_choices`: the row's own choices (those offered on this PC, and the row's value), then its list's items
  with their names; a preset's levels, then Custom while it is the value (`#presets`).
- `cfg_menu_offered`: whether the menu offers a value now ([values a PC may lack](#values-a-pc-may-lack)).
- `cfg_menu_set`: `CFG_SET_DONE`, `SAME`, `NO_VALUE` (a link), `BAD_VALUE` with the reason (`[not-offered]` for a
  value this PC lacks), `NO_ROW`.
- `cfg_menu_restore`: one row, one page (with the pages its links open), or every row; returns how many changed.
- `cfg_menu_restart_list`: the rows waiting for a restart.
- `cfg_menu_advanced_changed`: the advanced rows whose run value is not the default, whoever set it, for the bug
  report's "advanced settings changed" line.
- `cfg_menu_live_unwatched`: the self-tests' start check.

### Values a PC may lack

A choice can require a capability. For example, the Method row uses `{ value = "dlss", capability = "dlss" }`.
The file, command line and environment accept a portable preference. When the hook cannot confirm it,
`cfg_menu_choices` omits it, `cfg_menu_offered` returns 0 and `cfg_menu_set` refuses it with `[not-offered]`.
This includes the stored value. `menu_value` projects the default into the visible row and every visibility
rule that depends on it. Loading a file on another GPU or viewing the row does not rewrite the preference.
Changing the method intentionally saves the new choice.

The generator refuses a capability that is not declared, one on a row that is not a `choice` or that has a `list`,
and one on the row's default (a PC without the capability gets the default). In C the choice's `needs` is
`CFG_NEEDS(CFG_CAP_X)` (the capability plus one, so 0 is "none" and a zeroed choice needs nothing); the user page adds
"Offered when <the capability's text>." to the choice's cell. The launcher cannot call these hooks. The generator
omits choices and rules marked `launcher = false`, including engine-specific names. Its portable choices are
Game original, Off and Automatic. The game performs the final check on the selected Vulkan device.

### The facts file

The launcher shows the same rows without opening a graphics driver, so the game leaves it what it found:
`pc-facts.tsv` beside `settings.toml`, written 5 s after the window opens (`cfg_facts.c`, called by
`runtime/app/desktop.c`), when every module has answered its capability. Tab-separated lines: `facts 1` (the format),
`capability <name> <0|1>` for each capability of the table, `gpus <value> <name>` for each graphics card,
and the same with `displays` and `display-modes`. The launcher
ignores a file of another format, goes by the installed upscaler libraries while there is none, and treats `gamepad` as always there: one may be connected at any time. It is
information, not a setting: deleting it only makes the launcher offer less until the next run.

### When a row is shown

All of a row's `visible` rules must hold. A setting rule reads the other setting's shown value (a waiting change
counts); a capability rule asks the owner's hook now, and no hook counts as absent. The state names the first rule
that fails, so the menu can say why ("shown when the keyboard plays", "shown when this PC has more than one graphics
card").

### The Advanced tab

A switch gets a row there only if a helper would ask a player to flip it (to compare, or to name a failing GPU job in
the log). An "as before <date>" switch, one that keeps the old way only to compare against, loses its row two releases
after its default was proven (`docs/tested/settings.md`); it stays an option of the command line. Switches that need a
development PC have no row: `vk-translate` (the project's shader tools) and `vk-validation` (the Vulkan SDK) were
removed in plano-23 stage 1. A settings file that still names one keeps the line and warns that it is not a player
setting (Precedence, above). The tab's first section, Pacing, holds `slot-phase`, the expert row that left the
Display tab.

### Restoring defaults

`CFG_RESTORE_ROW` puts one row back. `CFG_RESTORE_PAGE` does every row of a page and of the pages its links open
(the Advanced tab's "restore this tab"); `CFG_RESTORE_ALL` every row. The last two leave `restore = false` rows alone.
A restore is a set to the default: a `live` row applies at once, a `restart` row waits. A value the command line holds
stays the run's.

### Presets

(plano-23 stage 5.) A preset row sets several rows of its section in one step, as a Quality row sets the rows below
it. It holds no value of its own, so it cannot contradict them:

```toml
[[row]]
id = "quality"
page = "graphics"
section = "quality"
kind = "preset"
levels = [{ name = "low", set = { scene-scale = "67", aniso = "game" } },
          { name = "game", set = { scene-scale = "100", aniso = "game" } }]

[[row]]
setting = "scene-scale"
...
under = "quality"
```

- Its value is the level whose values all its rows show (a waiting change counts), else `custom` (Custom). The menu
  offers its levels in order, and Custom only while it is the value; choosing Custom does nothing (`CFG_SET_SAME`).
- Choosing a level checks every row's value (the table's and the owner module's checks) and then sets them all: one
  refusal sets none. It shows the Restart tag while one of its rows waits for a restart, and the changed dot while one
  is not at its default. Restoring the preset (X on it) restores its rows; restoring a page or every row restores them
  as rows. It is never in `settings.toml`, and it takes effect as its rows do (`applies` is `restart` when one of them
  is, made by the generator).
- The rows under it are drawn `UI_UNDER_INDENT` (28) further in (`CFG_ROW_UNDER`).
- Texts: `setting.<id>.label`, `.help`, `setting.<id>.choice.<level>` and `.help`, and `setting.<id>.choice.custom`
  and `.help`.
- The generator refuses: a preset with a setting, `applies` or `under`; fewer than two rows under it or two levels; a
  row under it that is not a toggle, choice or slider with a setting, or not after it in its section; `under` naming
  a row that is not a preset; a level named `custom` or twice; a level that sets a key that is not a row under it, or
  does not set every one of them; a value the row would refuse (its type, a strict row's choices, a slider's steps);
  two levels with the same values; a table where no level is every row's default (that level is the preset's
  default).
- C side: `CFG_KIND_PRESET`, `CfgRow.preset` (a `CfgPreset`: the rows, the `CfgLevel`s with one value per row, the
  Custom texts), `option` -1. The launcher gets one setting whose choices each `set` every row under it and whose
  `defaults` are theirs; the players' page a table of the levels.

No row of the run's table is a preset yet: the plan ships the Quality row once it has two rows under it (3D scene
resolution, and texture filtering or a percentage of plano-23 stages 3b and 4). Its levels must then include one
equal to every row's default: since `scene-scale`'s default is `100` (stage 3a), the plan's "Game original" level
(`scene-scale = game`) is not that level; see the plan's open question.

### The generator

`uv run python tools/settings/gen.py` writes `runtime/core/base/cfg_table.c`, `docs/user/settings.md` (English),
`recomplauncher.json`'s `config`, `groups` and `settings` (other keys of that file are kept; a new file gets `$schema`,
`format` and `name`) and the launcher's table of languages, `launcher/core/src/languages.rs` ([Languages](#languages)). `--check` writes nothing and fails when an output differs from what the table gives, a string
is missing (above), or the capabilities and lists differ from `cfg_hooks.h`; the gate runs it (step 14).

The launcher's block: `config` names `{data}/config/settings.toml` in TOML; each setting has its tab's English name as
`group` (the Advanced tab's group is marked `advanced`), its label and help, `when` from its visibility rule, and
`choices` whose `set` writes the option's TOML value (`true`, `5`, `"auto"`), as the RecompLauncher's schema says.

## What the console does

The console's own settings (language, controllers, vibration) live in the system settings, not in the game. The
game has no settings of its own beyond its saves. A default here is what the console does, so a player who changes
nothing gets the console's behaviour, unless AGENTS.md's "PC first" made a way measured better on a PC the default;
the console's way is then one of the row's values. The menu's fact says "Default", not "the game's default", for
that reason; the texts say which value is the console's.

## What we do the same and where we differ

- Same: the defaults. The players come in the order their controllers connect, and the language is the system's
  (here the PC's, `language = auto`), as on the console.
- Different: these are PC settings the console does not have (the present mode, the GPU, the keyboard, the button icons, the
  Advanced tab). Most apply after a restart because their modules read them once at the start; that is what the code
  does today, not a choice of the table (`docs/tested/settings.md` lists where each is read).

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `config-dir` | `MTF_CONFIG_DIR` | `build/config` | the folder of `settings.toml` (with `RECOMPLAUNCHER_DATA`: above) |
| `game-speed` | `MTF_GAME_SPEED` | `realtime` | Display / Sync. Draw every picture (`per-frame`: the console's rule at the step's rate) or keep match speed when drawing falls behind (`realtime`: above 60 the match's rate steps down first, then pictures are left out). |
| `frame-rate-cap` | `MTF_FRAME_RATE_CAP` | `60` | Display / Sync. Limit the game to 30 or 60 drawn pictures per second, or (experimental) run a match at a rate above 60 from the row's list, a picture each step (`frame-pipeline.md#step-rate`). |

Every option, with its `--help` line, is in `cfg_table.toml`; the player settings are in `docs/user/settings.md`.

## How to test it

- Self-tests `settings-*` (`runtime/tests/test_settings.c`), on a made-up table and on the run's own:
  - `settings-toml`: the subset read, and ten lines outside it reported with their numbers;
  - `settings-precedence`, `settings-bad-values`: the four sources in order, a bad value in each;
  - `settings-round-trip`, `settings-unknown-kept`, `settings-not-written`, `settings-unreadable`: the file written
    and read back, lines kept, defaults and command-line values not written, an unreadable file never replaced;
  - `settings-visibility`, `settings-appliers`, `settings-checks`, `settings-restore`, `settings-lists`,
    `settings-menu`: the menu's interface with fake hooks;
  - `settings-live-rows`: on the run's table, no live row without an applier, and each live row's module copy
    changing through the menu;
  - `settings-players`: the players' and keys' checks on the run's table, through the menu and through a file;
  - `settings-removed-rows`: an old file naming `vk-translate` and `vk-validation`, rows no more, is read without
    error on the run's table: both stay at their defaults, the line after them is read, and both lines are kept when
    the file is written again;
  - `settings-next-start`: one start changes every row through the menu, a second start (a new store, the modules
    registered as `main.c` does, the file read) has each value from the file, and the modules read it;
  - `settings-old-names`: an alias on a made-up table from the command line (`--fast 0`, bare, `--fast=7` refused),
    the environment and the file (read, rewritten under the new key; the new name first or after it wins; a wrong
    type refused), with the new name winning in each layer; the real table's `--vsync` an option word;
  - `settings-old-types`: on the run's table, `vk-pools-lazy = false` read as 0 and written back as `0`, `true` as 1,
    `2` as 2, `3` and `"2"` refused; a bare `--vk-pools-lazy` is 1 and leaves the next option's words alone,
    `--vk-pools-lazy 2` is 2; `cfg_option_words` agrees.
  - `settings-scene-scale-old-name`: the real table's `game-scene-scale` on the command line, in the environment and
    in a file (off is the default 100 and its line leaves the file; on is written as `scene-scale = "game"`); a value
    of stage 3b (75) refused by the row;
  - `settings-values-a-pc-may-lack`: on the run's table, the Upscaler's `dlss` and `fsr` left out and refused
    (`[not-offered]`) until a fake hook answers yes; Quality, DLSS model and Sharpness shown and hidden with the
    engine (the model also needs `dlss`); a saved engine whose capability goes away hidden and
    refused until the capability returns; a file's `upscaler = "dlss"` read and kept without the capability; the old
    `vk-view-provider` read from a file (rewritten as `upscaler`), `copy` there unused and dropped, `off` on the command
    line read as `game`, `--upscaler copy` accepted; `vk-dlss-mode` and `vk-fsr-sharpness` lines kept as unknown keys;
  - `settings-preset`: a preset on a made-up table: its value derived from its rows (at the default, the Restart tag
    of a restart row under it), a level set and written (the preset itself never), the same level again, an unknown
    level, Custom after one row changed (offered last, only then; choosing it changes nothing), a level one of whose
    rows a check refuses (none set), restoring it (its rows, not the section's other row), a page's restore, no live
    row of its own.
- `tests/test_settings.py`: the generator on a made-up table and repository (its refusals, the keys, the strings and
  hooks checks, the three outputs, check mode, `was_bool` and its refusals; a preset's refusals and outputs,
  `PresetTests`; a choice's capability, its C `needs`, its user-page sentence and its refusals,
  `test_values_a_pc_may_lack`; the language list's refusals, own names, the launcher's table, the `languages = true`
  row and `strings_todo.py`, `LanguageListTests`) and the real table's outputs against the committed files.
- Self-tests `ui-glyphs` (above), `ui-wrap` and `ui-menu-fit` (every language: `ui.md#how-to-test-it`); the
  launcher's `texts::tests` (the language a system's tags pick, on a made-up list).
- `uv run python tools/settings/gen.py --check` (gate step 14).

What each setting's proof is, and what is not proven yet: `docs/tested/settings.md`.

## Known problems

- Most settings apply after a restart. Those of `runtime/gfx` and `runtime/video` could become live with an applier
  on their side; none is wired (`docs/tested/settings.md` lists the candidates).
- Of the capability and list hooks, the upscaler hooks (`runtime/gfx/vk`, `vk_upscale.c`) are provided: the GPU
  row and the players' controllers list show only their own choices, and the rows that need a gamepad or HD rumble
  stay hidden in the menu.
- The refusal reasons (`why`) are English text for the log; the menu (M3) needs text keys for the ones it shows.
- The launcher block has no slider kind (no slider row exists yet) and leaves out capability rules.
- The file's comments are not kept when the runtime rewrites it.

## Code files

`runtime/core/base/cfg_table.toml` (the table), `cfg_table.h`, `cfg_table.c` (generated), `cfg_hooks.h`,
`cfg_file.c/.h` (the TOML subset), `cfg_store.c/.h` (layers, the file, hooks), `cfg_facts.c/.h` (what the PC has, for the launcher), `cfg_menu.c/.h` (the menu's
interface), `cfg.c/.h` (the run's store and the reads every module makes); `runtime/input/npad.c`, `input.c` and
`runtime/core/kernel/kern_ipc.c` (appliers and checks); `tools/settings/` (the generator); `assets/strings/`;
`runtime/tests/test_settings.c`, `tests/test_settings.py`; the languages: `assets/strings/languages.tsv`,
`tools/settings/menu_languages.py`, `strings_todo.py`, `runtime/ui/ui_strings.c`, `launcher/core/src/languages.rs`
(generated) and `texts.rs`.
