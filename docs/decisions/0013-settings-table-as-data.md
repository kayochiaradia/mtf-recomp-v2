# 0013. The settings table is a data file; the C table, the player page and the launcher's settings are generated

Status: accepted (2026-12-08, plano-7 stage M1). Changes ARCHITECTURE.md section 7 (precedence) and section 4's
"Setting" row (`settings.toml`, not an ini file), applied with this note.

## Question

ARCHITECTURE.md section 4 asks for one declarative table of settings from which the menu, the settings file,
`recomplauncher.json` and the docs come. Until now the table was a C array in `cfg.c` (key, variable, type, default,
range, `--help` line): enough for the command line and the environment, with nothing for a menu (pages, kinds,
choices, live or restart, visibility, texts). Where should the full table live, and how do the other outputs follow
from it?

## Options weighed

1. **C stays the source.** The menu's metadata as more C initialisers; a Python tool parses the C to write the
   player page and the launcher file. One language for the runtime, but parsing C initialisers (macros, designated
   fields, string concatenation) is fragile, and every check of the table runs in C or in a C parser.
2. **A data file is the source** (TOML, read by Python's `tomllib`), and a generator writes the C table, the player
   page and the launcher's block, checking the table, the strings and the hooks' enums on the way. The C table is
   generated and committed, so building the runtime needs no Python.
3. **The runtime reads the data file at start-up.** No generated C, but the runtime would carry a TOML parser for its
   own table, a missing or edited file would change the runtime's options, and the checks would run only at start-up.

## Choice

Option 2. `runtime/core/base/cfg_table.toml` is the table; `tools/settings/gen.py` writes `cfg_table.c`,
`docs/user/settings.md` and `recomplauncher.json`'s `config`, `groups` and `settings`, and its `--check` mode is gate
step 14. Every check of the table (a default among its row's choices, slider steps, visibility rules naming player
settings, sections used, pages reachable, advanced tabs last, the launcher's limits) runs once, in one place, before
anything is built. The runtime's own check is the one only it can make: every row marked live has its module's
applier (`cfg_menu_live_unwatched`, at self-test start-up).

With it, for the player's file:

- `settings.toml` (TOML, as the RecompLauncher's `config` writes it) in `config-dir`, or in the launcher's data folder
  when it starts the game; keys are the options' names at the top level;
- precedence, highest first: command line, environment, settings file, default (an installation profile, such as the
  Steam Deck's, would sit between the file and the default when one exists);
- only player settings, only when changed from the default, written atomically on each change; unknown keys kept.

`docs/dev/reference/settings.md` describes all of it.

## What was measured

Nothing at run time was measured: a module's read is now a key lookup and an atomic load (before: the same lookup,
a plain load and, for numbers, a `strtoll` the store now makes once per change). `gen.py --check` took 0.16 s
(2026-12-08, the gate's PC). The self-tests `settings-*` and `tests/test_settings.py` pass (`docs/tested/settings.md`).

## What would make us revisit it

The runtime needing to read settings rows it was not built with (a mod's own settings), or the table growing past
what one TOML file keeps readable.
