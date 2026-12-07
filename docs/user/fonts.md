# System fonts

The console has built-in fonts (for names and system text, and the controller button icons). They come with the
console's system software, which this project does not use, so a font from your PC stands in for them: Arial on
Windows, DejaVu Sans on Linux.

`--shared-font <file>` (or `MTF_SHARED_FONT`) picks another TrueType (`.ttf`) or OpenType (`.otf`) font file. A
collection file (`.ttc`) is not accepted.

## Known limits

- The stand-in fonts have no button icons: where the game shows a controller button inside system text, you may see
  nothing or a box.
- With a Latin font, Chinese, Japanese and Korean system text cannot show; pick a font that has those characters if
  you need them.
- If no font is found, the game stops at start and says so: set `--shared-font`.
