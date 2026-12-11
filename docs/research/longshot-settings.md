# What the settings table read (plano-7 M1)

Read 2026-12-08 for the settings table, `settings.toml` and the menu's interface (`../dev/reference/settings.md`,
decision `0013-settings-table-as-data.md`). Ideas only: no code, no text and no file of any source below was copied.

## Sources

| Project | Where | Version or commit | Licence | Use |
|---|---|---|---|---|
| Longshot (a static recompilation of another console game, an adventure game, not this one) | the reference checkout under the main tree's `build/reference/longshot` (ignored by git) | its working tree at local `main` 802ab11 (the clone's `origin/main` is 02d8671; the files were read in the working tree, not through git) | GPL-3.0 | ideas about the menu's settings, below. No code, no text, no key list |
| RecompLauncher's schema | https://recomplauncher.com/schema/recomplauncher.json | fetched 2026-12-08 | (a published schema) | the shape of `recomplauncher.json`'s `config`, `groups` and `settings`: `config` formats (toml, ini, json) and `{data}`, a TOML value written as given (strings keep their quotes), `when`, `defaults`, `group`, `advanced`, `slider` |
| the old project (`<home>\MarioTennisFeverRecomp`), mk8-pc-recomp, totk-pc-recomp | their `recomplauncher.json` files | read 2026-12-08 | (the projects' own) | how a recompilation's launcher file looks in practice; nothing taken beyond the schema's shape |

## What Longshot does, read in its tree

- **A saved setting's key is its id, never its label.** Its test of the saved keys (`tests/test_menu_ini_keys.py`)
  says why: a key once made from a row's label moved a player's value to a new line when the row was renamed. Here a
  key is the option's name, at the top level of `settings.toml`, so neither a new label nor a move to another tab
  changes it.
- **Every text a player sees exists in every language the game ships**, checked by a test
  (`tests/test_i18n_complete.py`), with a list of names left untranslated on purpose. Here the generator's check
  plays that part: every key the table names, in `en.json` and `pt-BR.json`, with matching placeholders; language
  names (each language's own name) are the one text that must be the same in every file.
- **The launcher's settings are the menu's rows** (`tests/test_recomplauncher_json.py`: every settings key of its
  `recomplauncher.json` is a row of the in-game menu). Here both come from one table, so they cannot drift.
- **Rows are declared as data** (each of its mods' `mod.toml`: label, help, choices, conditions for when a row is
  shown, locked or needs a restart). Here the rows are data too (`cfg_table.toml`), with `applies` and `visible`; its
  mod system, its condition language and its menu code were not taken.
- **A tab for developers' switches** (its "Debug" tab). The owner's choice for this project (plano-7 section 7,
  2026-12-08) is an **Advanced** tab, last and always shown, with a notice at its top, its changed rows listed for a
  bug report, and its own "restore this tab".

## What was not taken

Longshot's code (Rust, TypeScript, Python), its texts and translations, its settings' names and keys, its mod and
permission system, its `settings.ini` history, and its launcher file's steps. Its facts about the game were not
needed for this stage.

## Organizing video settings

The local MKW-Recomp checkout (MIT, 97364a25) separates Screen from Graphics. Its
`runtime/ui/menu/settings_tabs.cpp` places presentation on Screen and internal resolution in a Resolution section.
TotK-Recomp (MIT, 1657c6b4) places the window, frame limit and V-Sync together ahead of render scale and the
upscaler in `recomplauncher.json`. Longshot (GPL-3.0, 8fd3b3be) exposes frame pacing, resolution and output
resolution separately in its launcher manifest. MTF keeps the existing Graphics tab and groups display timing,
image quality, window behaviour and graphics device selection by task. All three references were read locally.
