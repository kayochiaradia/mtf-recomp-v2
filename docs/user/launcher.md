# Starting the game: MTF Recomp.exe

Double-click **MTF Recomp.exe**. The game opens. There is nothing to type and no black console window: the launcher
starts the game, waits out of sight, and ends when the game ends. Closing the game's window ends the launcher too,
without a word.

## Where it is

- In a checkout of the project, after `uv run python tools/build/build.py`: `build\MTF Recomp.exe`. It replaces
  `build\jogar.bat`, which is no longer needed (the file is not versioned; delete it or keep it, nothing reads it).
- In an installation: beside `mtf-recomp.exe`.

You can make a shortcut to it, pin it to the taskbar, or start it from a terminal. It always finds the game from its
own place, so where the shortcut starts it does not matter.

## What it chooses for you

- The graphics: Vulkan (`--gpu vulkan`), the way to play.
- The processor's build: the fastest the PC can run (`avx2`, else `noavx2`).
- In a checkout, your saves go to `build\save-dono`, apart from the tests' saves.

Everything else is your settings: the game's menu and `settings.toml` (`settings.md`). The launcher does not
change them. Anything you type after its name is handed to the game as it is:
`"MTF Recomp.exe" --fullscreen 1`. An option you give (`--gpu`, `--save-dir`) wins over the launcher's.

## A second double-click

Only one game runs per installation. Double-clicking MTF Recomp.exe again while the game is open brings the game's
window to the front (and restores it if it was minimised) instead of starting another.

## When something goes wrong

A message box, in your language (English or Portuguese; English when yours is not there), says what happened, the
game's exit code and where its log is (`build\logs\` in a checkout). Cases with their own message:

| You see | What it means | What to do |
|---|---|---|
| The game's program was not found | no `mtf-recomp.exe` where the launcher looked (the box lists the paths) | build the game (a checkout) or install it again |
| The game's files are not prepared | the game could not read its data (exit 2) | prepare the game from your copy again (`docs/dev/setup.md`) |
| The game could not start its graphics (Vulkan) | no Vulkan 1.3 driver | install or update the graphics driver |
| Your processor is too old, or has no AVX2 and only the avx2 build exists | the build does not run on this PC | build the other one (`--variant noavx2`) |
| The game stopped responding (exit 3) | it drew no picture for two minutes; the log says what each part waited for | send the log with the bug report |
| Any other code | the box explains the code | send the log |

A message box cannot be copied as text; the log's path is written in it so you can open the file.

If you end MTF Recomp.exe in the Task Manager, the game ends with it (the launcher and the game are tied together by
Windows); end the game itself and the launcher ends too.

For developers: `docs/dev/reference/launcher.md`.