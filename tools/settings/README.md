# tools/settings

(plano-7 M1) The settings table's generator (decision `docs/decisions/0013-settings-table-as-data.md`): everything
made from `runtime/core/base/cfg_table.toml`, and the checks of the table and its strings. Reference:
`docs/dev/reference/settings.md`. Standard library only (`tomllib`); run with `uv run python`.

| File | Contents |
|---|---|
| `gen.py` | The command: writes `runtime/core/base/cfg_table.c`, `docs/user/settings.md`, `recomplauncher.json`'s settings, `launcher/core/src/languages.rs` and `rows.rs`; `--check` writes nothing and fails when one differs, when `assets/strings/` lacks a text, or when the capabilities and lists differ from `cfg_hooks.h` (gate step 14) |
| `settings_table.py` | Reads the table into checked objects (every rule of `settings.md#the-table`, all errors at once) and lists the text keys it names |
| `menu_languages.py` | Reads and checks `assets/strings/languages.tsv`, the one list of languages (`settings.md#languages`), with their files, own names and the launcher's table |
| `launcher_rows.py` | The settings menu's rows as Rust data for the launcher's window (`launcher/core/src/rows.rs`; `docs/dev/reference/launcher.md#the-settings`) |
| `strings_c.py` | (plano-7 M3) `assets/strings/*.json` compiled into a C header for the settings menu (`build/gen-ui/ui_strings_data.h`, written by every build when a strings file is newer; `runtime/ui/ui_strings.c`), with the list's languages, the font each prefers and the console languages `auto` follows, without the launcher's own `launcher.*` texts (the launcher embeds the files: `launcher/core/src/texts.rs`) |
| `strings_todo.py` | Lists the keys of `en.json` a language file lacks (with the English text, ready to paste and translate) and those it has that `en.json` does not: a translation pass's work |
| `settings_emit.py` | The three outputs: the C table, the player page (English) and the launcher's `config`, `groups` and `settings` |

Tests: `tests/test_settings.py`.
