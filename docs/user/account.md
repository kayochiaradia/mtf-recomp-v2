# Your user, its picture and the clock

## The user

The game needs a console user, as on the console. The first time you run it, one is made for you, named "Player",
and kept in `build/save/account/` (the folder of `--save-dir`). Your saves belong to that user: keep the folder and the
game finds them again.

## Copies of your save

The game keeps the last 10 states of your save by itself, one for each time you played and the save changed. An
installed game keeps them in `save-backups`, beside the `save` folder. Each copy is a folder named by its date and time.

To go back to one, close the game first. Open your save's folder (`save/<numbers>/account-<numbers>`), read the name
written in the file `current` (for example `c3`), and copy the files of the chosen state over those in that folder.

## Bring a save from elsewhere

If you played on an emulator, in another recompilation or have a copy from a console backup tool (JKSV), the launcher
can use that save:

1. Close the game and open **MTF Recomp.exe**.
2. Press **Import a save** and choose the folder that has `save400.dat` inside, or a `.zip` with it. A folder
   above it works too; with several saves, the newest is taken.
3. The window says it was imported. Press **Play**. (If it says the game is open, close the game and import again.)

It replaces the save you have here. That one is copied first to `save-backups`, in a folder named `before-import-1`
(then `-2` and so on), which the game never deletes. To go back, import that folder. Saves from a console or an
emulator have not been tested yet, only from the older recompilation.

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
