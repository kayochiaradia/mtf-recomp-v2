# 0019. The launcher opens a window with the game's settings

Status: accepted, 2026-12-22. Completes stage 2 of [0014](0014-launcher-in-rust.md).

## Question

The owner (22/12): "tem uns que tem um launcher antes de abrir o jogo que da para mexer nas configs. Veja qual fica
melhor e implemente aqui". Which of the launchers of the other recompilations fits this project?

## Options weighed

| Way | Seen in | For and against |
|---|---|---|
| The game's own program opens a launcher page before it boots | several N64-family recompilations | one program; but a game that crashes takes its explanation with it, and it needs a working graphics driver to say there is none |
| A separate program with Play, settings and the setup, staying open | mkw-recomp, Longshot | survives a crash and tells it, settings before the first start; two places show the same settings |
| Only the RecompLauncher's page | our `recomplauncher.json` | nothing to write; only for who installs that program |
| No window, as until now | ours, decision 0014 stage 1 | the fastest start; settings only inside the game |

## Choice

The second, inside `MTF Recomp.exe`, with the setup's own window technology (decision 0018) moved to a crate both use.
The rows come from the settings table and the file is the game's, so the two places cannot disagree. Setup stays a
separate program, as the owner decided on 11/12. The third keeps working, and the fourth is `--play`.

Setup became one page for the copy, the folder and the shortcuts, with a search for the copy: the five pages of before
asked for a click each to show one path.

mkw-recomp and Longshot gave the idea only; no code of either is in it.

## What was measured

The launcher is 3.8 MB (0.5 MB without a window), opens in 0.11 s, and uses no processor time beside the game
(`docs/dev/reference/launcher.md#the-window`).

## Revisit when

The window must be used with a gamepad from the couch, or the owner wants more than one game in it.
