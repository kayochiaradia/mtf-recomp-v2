# tools/settings

(plano-7 M1) The settings table's generator (decision `docs/decisions/0013-settings-table-as-data.md`): everything
made from `runtime/core/base/cfg_table.toml`, and the checks of the table and its strings. Reference:
`docs/dev/reference/settings.md`. Standard library only (`tomllib`); run with `uv run python`.

| File | Contents |
|---|---|
| `gen.py` | The command: writes `runtime/core/base/cfg_table.c`, `docs/user/settings.md` and `recomplauncher.json`'s settings; `--check` writes nothing and fails when one differs, when `assets/strings/` lacks a text, or when the capabilities and lists differ from `cfg_hooks.h` (gate step 14) |
| `settings_table.py` | Reads the table into checked objects (every rule of `settings.md#the-table`, all errors at once) and lists the text keys it names |
| `strings_c.py` | (plano-7 M3) `assets/strings/*.json` compiled into a C header for the settings menu (`build/gen-ui/ui_strings_data.h`, written by every build when a strings file is newer; `runtime/ui/ui_strings.c`), without the launcher's own `launcher.*` texts (the launcher embeds the files: `launcher/core/src/texts.rs`) |
| `settings_emit.py` | The three outputs: the C table, the player page (English) and the launcher's `config`, `groups` and `settings` |

Tests: `tests/test_settings.py`.
