# assets/strings

Every text of the settings: pages, sections, rows, choices, notices, and the menu's own texts (`ui.*`), by the keys
of `docs/dev/reference/settings.md#text-keys`. One JSON object per language, key to text:

| File | Language |
|---|---|
| `en.json` | English: also the text of `docs/user/settings.md` and `recomplauncher.json` |
| `pt-BR.json` | Brazilian Portuguese |

A setting's help says what it does, what the default is (what the console does) and when someone would change it,
in plain words. Both files hold the same keys; `uv run python tools/settings/gen.py --check` (gate step 14) fails on
a key the table names that a file lacks, a key nothing names, or placeholders that differ.
