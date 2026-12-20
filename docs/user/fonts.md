# System fonts and button icons

The console has built-in fonts: the game falls back to them for characters its own fonts lack, and draws the
controller buttons in its texts with them ("Press [A]"). They come with the console's system software, which this
project does not use. Instead it comes with fonts of its own, in the `fonts` folder beside the program:

- text in every language the game has, from the free Noto fonts (Noto Sans and Noto Sans CJK, SIL Open Font License);
- button icons drawn for this project, for Nintendo, Xbox, PlayStation and Steam controllers, other gamepads and the
  keyboard. They are our own drawings, not the manufacturers' logos.

The licence texts are in the same folder (`OFL-*.txt`).

## Button icons

By default the icons are those of the controller player 1 holds when the game starts: an Xbox controller shows LB, RB,
LT, RT; a PlayStation controller its shapes, L1, R1, L2, R2; the keyboard its keys (the keys of `--keyboard-map`).
With a Nintendo controller, or with no controller, they are the Switch's buttons, as on the console.

The face buttons follow the `--face-buttons` option ([Controllers](controllers.md#face-buttons)): with `label` (the
default) the game's A is shown as the button printed A on your controller; with `position`, as the button where a Switch
controller has its A. PlayStation controllers have shapes, so their icons follow the position either way.

The icons are chosen once, when the game starts: the game keeps each icon it has drawn, so changing controllers during
a run would mix two kinds. Plug the controller in before starting the game; if you change it later, the next start
shows the new one (the log says so). Automatic icons allow up to eight seconds at startup for a Bluetooth controller
to reconnect. If you are playing on the keyboard, pressing a mapped key ends the extra wait. An explicitly selected
icon family skips controller discovery for the font.

`--button-glyphs <value>` (or `MTF_BUTTON_GLYPHS`) picks a set instead of following the controller:

| Value | Icons |
|---|---|
| `auto` | the default: player 1's controller at the start |
| `nintendo` | the Switch's buttons, as on the console, whatever the controller |
| `xbox` | Xbox One and Series |
| `xbox360` | Xbox 360 (Start and Back) |
| `playstation` | DualSense and DualShock 4 |
| `dualshock3` | DualShock 3 (START and SELECT) |
| `steam` | Steam Deck and Steam Controller |
| `generic` | any gamepad: the four face buttons with the one to press marked |
| `keyboard` | the keyboard's keys |

## Options

| Option | Variable | What it does |
|---|---|---|
| `--button-glyphs <value>` | `MTF_BUTTON_GLYPHS` | which buttons the game shows (above) |
| `--font-dir <folder>` | `MTF_FONT_DIR` | where the project's fonts are, when they are not in `fonts` beside the program |
| `--shared-font <file>` | `MTF_SHARED_FONT` | use other fonts: one TrueType (`.ttf`) or OpenType (`.otf`) file for all, `system` (your system's font: Arial on Windows, DejaVu Sans on Linux), or `<type>=<file>` items joined by `;` for some of the six fonts only (`0` standard, `1` Chinese simplified, `2` its extension, `3` Chinese traditional, `4` Korean, `5` the button icons). A collection file (`.ttc`) is not accepted |

With `--shared-font` replacing font 5 the button icons are that font's, whatever the controller.

## Known limits

- The letters are Noto's, not the console's typefaces: the few characters the game takes from the system fonts look a
  little different from the console's.
- If the fonts are missing, the game stops at the start and says where it looked: reinstall, or set `--font-dir`.
