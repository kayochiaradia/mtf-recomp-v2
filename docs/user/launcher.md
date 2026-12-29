# Starting the game: MTF Recomp.exe

Double-click **MTF Recomp.exe** and its window opens. Press **Play** (or Enter) and the game starts.

![The launcher's first page](../images/launcher/en-ready.png)

## Its window

- **Play** starts the game. While it runs, the same place has **Show the game** and **Close the game**, which closes it
  as its own X does, with your progress saved. If the game does not close in 10 seconds, **Force it to close** ends it.
- **Quick settings** has the four most used: full screen, resolution, upscaling and the frame rate cap. The pages at the
  left have all the settings of the game's own menu, in the same places. A green dot marks what you changed;
  **Restore this page** puts a page back.
- Settings are locked while the game is open: change them in its menu (F1) then.
- After the game has run once on your PC, the Graphics page also offers what your graphics card supports.
- **DLSS 5** on the Graphics page adds NVIDIA's file, which you bring yourself ([how](graphics.md#dlss-5)).
- Players, keyboard keys and amiibo are set in the game's own menu.
- **Saves**, **Logs** and **Game folder** open those folders.
- **Import a save** brings the progress you have elsewhere ([how](account.md#bring-a-save-from-elsewhere)).
- **Mods**, at the left, adds mods and turns them on and off ([how](mods.md)).
- **Add to Steam** puts MTF Recomp in your Steam library, where Play starts the game at once. Close Steam first.
- If the game stops with an error, the window says why, and **Copy details** copies it for a bug report.

![The graphics page](../images/launcher/en-graphics.png)

You can close the window while you play: the game goes on. It also finishes a save or a mod it is copying first.

## Opening the game without the window

Make a shortcut to MTF Recomp.exe and add `--play` after its name in **Target**: `"C:\...\MTF Recomp.exe" --play`.
The RecompLauncher starts it that way too. Any option of the game does the same.

## Where it is

- In a checkout of the project, after `uv run python tools/build/build.py`: `build\MTF Recomp.exe`. It replaces
  `build\jogar.bat`, which is no longer needed (the file is not versioned; delete it or keep it, nothing reads it).
- In an installation: beside `mtf-recomp.exe`.

You can make a shortcut to it, pin it to the taskbar, or start it from a terminal. It always finds the game from its
own place, so where the shortcut starts it does not matter.

## What it chooses for you

- The graphics: Vulkan (`--gpu vulkan`), the way to play.
- In a checkout, your saves go to `build\save-dono`, apart from the tests' saves, and their last 10 states to
  `save-backups`, beside `build` ([your save's copies](account.md#copies-of-your-save)).

Everything else is your settings: the launcher's pages, the game's menu and `settings.toml` (`settings.md`) are the
same ones. Anything you type after its name is handed to the game as it is:
`"MTF Recomp.exe" --fullscreen 1`. An option you give (`--gpu`, `--save-dir`) wins over the launcher's.

## A second double-click

Only one game runs per installation. Double-clicking MTF Recomp.exe again while the game is open brings the game's
window to the front (and restores it if it was minimised) instead of starting another. If only the launcher is open,
its window comes forward.

## When something goes wrong

The window, or a message box when the game was started without it, says in your language what happened, the
game's exit code and where its log is (`build\logs\` in a checkout). Cases with their own message:

| You see | What it means | What to do |
|---|---|---|
| The game's program was not found | no `mtf-recomp.exe` where the launcher looked (the box lists the paths) | build the game (a checkout) or install it again |
| The game's files are not prepared | the game could not read its data (exit 2) | prepare the game from your copy again (`docs/dev/setup.md`) |
| The game could not start its graphics (Vulkan) | no Vulkan 1.3 driver | install or update the graphics driver |
| This PC's processor cannot run the game | the game needs an x86-64-v3 processor (AVX2, FMA, BMI2: Intel Core from 2013, AMD from 2015, every Ryzen), and there is no build for older ones | play on a PC with such a processor |
| The game stopped responding (exit 3) | it drew no picture for two minutes; the log says what each part waited for | send the log with the bug report |
| Any other code | the box explains the code | send the log |

If you end MTF Recomp.exe in the Task Manager, the game ends with it (the launcher and the game are tied together by
Windows); end the game itself and the launcher ends too.

For developers: `docs/dev/reference/launcher.md`.