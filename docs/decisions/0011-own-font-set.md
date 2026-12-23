# 0011. The project ships its own font set; the button icons follow player 1's controller, chosen at the start

Status: accepted (2026-12-07, the owner's decision; the start-time choice 2026-12-08 from the measurements). Follows
`0004-services-at-the-ipc-boundary.md` (`pl:u` is answered at the IPC boundary).

## Question

The game draws whatever its own fonts lack with the console's built-in fonts (`pl:u`): the substitute `?`, a few
symbols, and every button icon in its texts (private-use code points only the Nintendo extension font draws). Those
fonts are part of the console's firmware, which the project never asks for. Until now one stand-in font, the PC's own
(Arial, DejaVu Sans), served all six types: no icons ("Aperte ? + ?" on the title screen) and no Chinese, Japanese or
Korean where the system font has none. What should the six types hold, and which buttons should the icons show on a PC
whose player may hold an Xbox or PlayStation controller or use the keyboard?

## Options weighed

1. **The console's fonts, made from the player's firmware at setup.** Exact shapes, but it needs a firmware and keys
   (the input policy refuses both) and puts Nintendo's font data on the player's disk through our tool.
2. **The PC's system fonts** (the phase 5a2 stand-in). Nothing to ship, but no icons at all, and the coverage depends
   on the PC.
3. **A set of our own, shipped with the runtime:** text fonts made from free fonts that cover the console's scripts,
   and an icon font drawn for the project at the console's code points, with the meaning each has there.

For the icons' look on other controllers:

- a. Always the Nintendo buttons (what the console shows).
- b. The buttons of the controller in player 1's hands, by function (the game's A drawn as the button that does A's
  job), with an option to force a set.

## Choice

Option 3 with b, the owner's decision (07/12): free fonts (SIL OFL: Noto Sans for Latin, Greek and Cyrillic, Noto Sans
CJK for Japanese, Chinese and Korean), one per console font type, plus a button-icon font drawn by us at the Nintendo
extension code points, with one icon set per controller family (Nintendo, Xbox, Xbox 360, PlayStation with the
DualShock 3's differences, Steam, generic, keyboard), in our own style and without manufacturer logos. The option
`button-glyphs` defaults to `auto` (player 1's controller); `nintendo` is the console's behaviour. No path reads the
firmware; nothing of Nintendo's font files enters the project.

How it is built and served: `docs/dev/reference/fonts.md`. The fonts are made from pinned sources by
`tools/fonts/build_fonts.py` and shipped in `fonts/` beside the executable (they hold nothing of the game, so they are
not a setup step made from the player's copy). `ARCHITECTURE.md` changes with it: the setup's "make system fonts"
step and its `fonts` key are gone, and `fonts/` sits beside the runtime in section 11, not under `game/`.

What was learnt from the console's fonts, as facts only: a copy of the console's shared fonts that another project's
setup had made on the developer's machine was read once (the owner allowed it) for the six types' roles and sizes, the
vertical metrics, and what each extension code point depicts; no outline, image or table of it entered the project,
and the decoded copy was deleted (`docs/research/own-fonts.md`).

## The start-time choice (2026-12-08)

The game draws its first icons 0.59 s into the boot and keeps each glyph image it has drawn (measured,
`fonts.md#chosen-at-start`), so following a controller change during the run would mix two sets on screen. The family
is therefore chosen once, when the shared memory is made, after waiting at most 6 s for the controllers present at the
start (SDL's gamepads start later than 0.59 s: 0.03 to 5.03 s measured); a later change is logged for the next start.
Writing the glyph ids before the game maps the fonts also avoids depending on whether the font engine reads the
character map at each lookup.

## Changed while the game runs (2026-12-23)

This replaces the start-time choice above. The game has a way to drop its glyph images (what it does when its glyph
cache is full), so with `auto` the icons now follow the device in player 1's hands, and the wait at the start is gone
(`fonts.md#changed-while-the-game-runs`).

## What would make us revisit it

- A real controller of a family showing icons that do not match its buttons (`docs/tested/README.md#fonts`).
- The console's text metrics mattering for a layout (a system string wrapping differently from the console).
