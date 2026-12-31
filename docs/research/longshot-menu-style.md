# Longshot's settings menu, read for its measures

Read 2026-12-30 for the look of our settings menu (plano-50): the owner asked for the same style. Facts only: sizes,
colours and behaviour, written again in our own C. No code, text, font, picture or other file was copied.

## Source

| Project | Where | Commit | Licence | Use |
|---|---|---|---|---|
| Longshot (a static recompilation of another console game) | the owner's reference clone | `8935f03f1c8028ffe7fc2e6b74bb09d17ef8ad5b` (2026-12-30) | GPL-3.0 | the measures and behaviour below; read only, nothing run |

Files read: `game/crates/ui/src/menu_layout.rs` (where each part goes), `game/crates/ui/src/paint.rs` (tabs, focus, open
list, scroll bar), `game/crates/longshot-game/src/screens/menu_frame.rs` (banner, help card, hint bar),
`game/modapi/ui/kit.tsx` (rows and controls), `game/mods/menu/themes/modern-dark.theme.toml` (the default theme),
`game/crates/api/src/services/menu_input.rs` (the three sizes).

## What was taken as fact

- The parts and their measures: `../dev/reference/ui.md#the-frame`; the lengths, text sizes and colours: `ui_theme.h`.
- The three menu sizes: 0.867, 1 and 1.333 of the medium one.
- The behaviour: the hint bar hidden with the mouse, sections that close, a choice's values in a list over the card, a
  question in the page's place, parts moving in 0.18 s.

## What differs, and why

| Longshot | Here | Why |
|---|---|---|
| Its logo and its name | Our logo (`tools/brand/make_icon.py`), "MTF Recomp" in a cut of Encode Sans, a ribbon in five colours of our logo | its marks are its own |
| Its fonts, from its tree | Atkinson Hyperlegible Next and Encode Sans, fetched from their own projects (`../dev/reference/fonts.md#the-menus-faces`) | only fonts from their original source, under their own licence |
| Its Cyrillic, Chinese, Japanese and Korean | our font set's | the menu's face has no such letters |
| The help card stops at 40 % of the height and scrolls | It grows up to the page's card | our longest helps would be cut |
| An Exit entry, a search field, a compact mode, a choice of themes | Not there | we have no such functions; a control that does nothing is not drawn |
| Its key and button layout | Ours, unchanged | players know it |

The earlier reads: `longshot-settings.md` (settings as data), `perf-monitor-longshot.md` (the FPS counter).
