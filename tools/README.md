# tools

| Folder / file | Contents |
|---|---|
| `gate.py` | The project gate: ruff, unit tests, content check, coverage check, `doc:` references, lifter checks (compile check), the runtime's self-tests and the CPU refusal, the NVN names check, the dumped shaders, the SDK overrides, (phase 5b) the SM86 translation check over a dump, the system surface, (plano-7 M1) the settings table's outputs and strings |
| `build/` | (phase 3) `build.py`: the runtime and the game's C, compiled in parallel with cached objects, one executable for the one CPU level (x86-64-v3); `synth_guest.py` |
| `cpu/` | (phase 2) Checks of the lifter: coverage, differential test against Unicorn, compile check, spin-wait finder |
| `git/` | `check_content.py` and the `pre-commit` hook that keep game content out of git |
| `coverage/` | `make.py`: builds and merges `docs/coverage.tsv` from the survey (rows have a `kind`) |
| `survey/` | `imports.py`: lists the names the game's modules import (output under `build/survey/`); (phase 5a) `nvn_driver.py`, `nvn_names.py`: the game's NVN2 driver and the runtime's procedure list; (installer I2) `nvn_probe_check.py`: the program's probe against the survey |
| `gfx/` | (phase 5a) `capture_read.py`: reads and summarizes graphics capture files (`.nvncap`) |
| `shaders/` | (phase 5b) The SM86 translator over the game's shaders: the static extraction, the translation with its results table, the instruction class census, one program's decodes (each with the model `MTF_SM86_ENCODING` picks: a specification or the own table) |
| `sm86table/` | The project's own SM86 encoding table: its pinned sources, its coverage of the game's shaders and the game's evidence for its rows (no specification needed), and its check against a developer's specification, decode and GLSL |
| `fonts/` | The project's own font set for the built-in fonts (decision 0011): the text fonts made from pinned Noto fonts, the button-icon font drawn from `buttons.toml` with its per-controller glyph map, the specimen sheet |
| `brand/` | (plano-7 M2) `make_icon.py`: the project's icon and logo drawn from shapes (a tennis ball with a fever trail; nothing of Nintendo's), into `build/brand` by every build: the Windows icon resource, the logo PNGs and the menu's logo pixels (`docs/dev/reference/ui.md#logo-and-icon`); (plano-10) `mtf-recomp.manifest`, the executable's application manifest (per-monitor DPI v2, UTF-8 code page, `asInvoker`), copied beside the icon and linked as resource 24/1 (`docs/dev/reference/window.md#the-manifest`) |
| `ui/` | (plano-7 M2) `render_pages.py`: the settings menu's pages and the controller applet's screens drawn by the runtime's CPU rasteriser (`mtf-recomp --ui-render`) and compressed into `docs/images`; `--golden` replaces the golden picture of the `ui-golden` self-test |
| `perf/` | `prof_report.py`: names what the sampling profiler (`--prof`) saw: top functions per thread, and per slow frame what every thread did (`docs/dev/reference/profiler.md`) |
| `settings/` | (plano-7 M1) `gen.py`: from `runtime/core/base/cfg_table.toml`, the runtime's C table, `docs/user/settings.md` and `recomplauncher.json`'s settings; checks the table, the strings of `assets/strings/` and the hooks' enums (`--check`, gate step 14) |
| `prepare/` | (phase 1) reading the player's copy: `.nup` reader, game source check, ExeFS extraction; (phase 3) the RomFS map (`romfs.py`) |
| `release/` | (installer I4) `make_release.py`: assembles the package a player installs from (`docs/dev/reference/release-package.md`) |
| `setup/` | (installer I3) The step runner: prepares the game in an installation from the player's copy (steps with keys and resume, one JSON event stream, the RecompLauncher's lines); `dev_install.py` assembles an installation folder from a checkout's build (`docs/dev/reference/setup-steps.md`) |
