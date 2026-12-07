# Your user, its picture and the clock

## The user

The game needs a console user, as on the console. The first time you run it, one is made for you, named "Player",
and kept in `build/save/account/` (the folder of `--save-dir`). Your saves belong to that user: keep the folder and the
game finds them again.

## Your picture

The game shows the user's picture (on the console, the icon you chose). Yours is `build/save/account/image.jpg`. The
first run puts a plain blue square there. To use your own picture, replace that file with one that is:

- a JPEG saved as "baseline" (not "progressive"; most editors save baseline unless told otherwise),
- exactly 256 x 256 pixels,
- at most 128 KB.

The game reads it when it starts. If the file is not like that, the game gets the plain square and the log
(`build/logs/`) says why.

## Date, time and time zone

The game's clock is your PC's: the date and time it shows, and its time zone, are the ones your PC is set to. There is
nothing to set here; change the PC's own settings if they are wrong.
