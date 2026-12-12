# assets/strings

Every text of the settings: pages, sections, rows, choices, notices, the menu's own texts (`ui.*`) and the launcher's
(`launcher.*`), by the keys of `docs/dev/reference/settings.md#text-keys`. One JSON object per language, key to text,
in `en.json`'s order; the languages are the rows of `languages.tsv` (`settings.md#languages`).

| File | Contents |
|---|---|
| `languages.tsv` | The list of languages, in the menu's order: code, own name, preferred font, the console languages `auto` follows, the system tags the launcher follows |
| `glossary.md` | Each language's terms (full screen, resolution, controller...) and register, so a later pass stays consistent |
| `en.json` | English: the fallback of any missing text, and the text of `docs/user/settings.md` and `recomplauncher.json` |
| `pt-BR.json` | Brazilian Portuguese |
| `es-419.json` | Latin American Spanish |
| `es-ES.json` | European Spanish |
| `fr.json` | French |
| `de.json` | German |
| `it.json` | Italian |
| `nl.json` | Dutch |
| `pl.json` | Polish |
| `ru.json` | Russian |
| `ja.json` | Japanese |
| `ko.json` | Korean |
| `zh-Hans.json` | Simplified Chinese |
| `zh-Hant.json` | Traditional Chinese |

A setting's help says what it does, what the default is (what the console does) and when someone would change it,
in plain words. A translation says the same in the words a player of that language expects in a PC game's settings:
the terms of that language's Windows, console and Steam translations, the register games use in it, numbers and
units as the language writes them (`130 %` with a no-break space in French and German, `60 Hz`), and the
placeholders (`{n}`), product names (DLSS, FSR, Vulkan, DualSense, amiibo, RenHDrum) and file names unchanged.

## Adding a language

1. Its file, `<code>.json`: `en.json` with every text translated (`pt-BR.json` as a second reading of the intent),
   the same keys in the same order.
2. Its row in `languages.tsv`: the code, its own name, the font it prefers (`standard`, `sc`, `tc`, `ko`), the
   console's codes that pick it and the launcher's other tags.
3. Its terms in `glossary.md`.
4. `uv run python tools/settings/gen.py` (the menu-language row's choices, the players' page, the launcher's table),
   then the gate: the self-tests `ui-glyphs` (its characters in the shipped fonts), `ui-menu-fit` (its labels and
   values fit) and the launcher's tests run over every language. `--ui-render=DIR --menu-language=<code>` draws its
   pages to look at.

## The checks

- `uv run python tools/settings/gen.py --check` (gate step 14): every text a row names in every file, the same keys
  in every file, `{placeholders}` alike, the language names alike and the list's.
- `uv run python tools/settings/strings_todo.py [code ...]`: the keys a file lacks (with the English text) or has
  beyond `en.json`, for a pass after `en.json` changed.
- The self-tests `ui-glyphs`, `ui-wrap` and `ui-menu-fit` (`docs/dev/reference/ui.md#how-to-test-it`), and the
  launcher's `texts::tests`.
