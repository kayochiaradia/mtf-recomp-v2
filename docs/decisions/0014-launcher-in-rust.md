# 0014. The launcher is a Rust program in `launcher/`, built into `build/MTF Recomp.exe`

Status: accepted (2026-12-09, stage 1 of the launcher; stage 2, the window, is [0019](0019-launcher-window.md)). Adds "Rust (the launcher)" to AGENTS.md; no change to
ARCHITECTURE.md's rules, which the launcher follows (a pure core, one platform seam).

## Question

The owner (09/12): "eu quero que você comece a criar o exe do nosso projeto para abrir o jogo já, sem ter que executar
por linha de comando". Until now he opened the game with `build\jogar.bat`, which went to the repo root and ran
`build\bin\avx2\mtf-recomp.exe --gpu vulkan --save-dir build\save-dono`. What is the program that replaces it, in
what language, and where does it live? Later the same day he chose the language: "escreva o launcher em rust".

## Options weighed

Where it lives:

1. **Inside the runtime** (a mode of `mtf-recomp.exe` that starts itself). One file, but the runtime would have to
   start the game that is itself, the failure messages would come from the program that failed, and a game that
   crashes takes its explanation with it.
2. **A separate program in `runtime/`, in C**, built by `build.py` like the rest. Reuses `cpucheck.c`, but the runtime
   tree is the console's replacement (ARCHITECTURE.md): a launcher is not that, and it was ruled out by the language.
3. **A separate program in its own top-level folder, `launcher/`, in Rust**, with its own Cargo workspace. Own
   dependencies and own checks that touch nothing of the runtime's build, `tools/build/build.py` only calls it.

Choice 3. The language is the owner's; the place follows from it: Cargo wants a package tree of its own, and the
runtime's C sources stay untouched (none was edited for this).

Shape: a library crate with all the logic and no operating system (`launcher/core`, `forbid(unsafe_code)`, tested
anywhere) and the Windows program (`launcher/app`), joined by one trait, `Platform`. The stage-2 window and a Linux
platform are further implementations of it.

## Choice, in short

- `build/MTF Recomp.exe` for a checkout (the launcher in `build/`, the game in `build/bin/avx2/`, the working
  folder the repo root, the saves in `build/save-dono`), and the same program beside `mtf-recomp.exe` in an installation.
- It passes `--gpu vulkan` and, in a checkout, `--save-dir`; the rest is the game's settings table, `settings.toml` and
  the player's own arguments, passed on unchanged.
- The variant by the processor: the level counted as the runtime counts it, through std's feature detection, which
  includes the operating system's XSAVE/XGETBV check.
- No window while the game runs; a message box (system language) only for a start that failed or a failure exit code,
  with the runtime's exit-code meaning and its log's path.
- A job object with kill-on-close so the game never outlives its launcher; one instance per installation.
- Toolchain pinned in `launcher/rust-toolchain.toml` (1.97.1), found by path; `Cargo.lock` committed; builds offline
  after one fetch; dependencies `serde_json` and `windows-sys` only (`THIRD_PARTY_NOTICES.md`).
- The gate runs `cargo fmt --check`, `clippy -D warnings` and `cargo test`.

Details: `docs/dev/reference/launcher.md`.

## Stage 2 (not adopted): the window, the Rust candidates

Stage 2 is a launcher window: the player's library of installed games, settings next to the game's menu, update and
setup, controller navigation. Nothing is adopted here; the comparison is for the owner's decision. Figures are the
projects' own claims and the author's knowledge at 2026-12-09, not measured with this program; to measure before
choosing: the size of a window with a list and a button, on Windows, release profile as in `launcher/Cargo.toml`.

| | egui / eframe | iced | Slint | plain Win32 (windows-sys) |
|---|---|---|---|---|
| Licence | MIT or Apache-2.0 | MIT | GPL-3.0, a royalty-free licence with attribution (for desktop apps), or a commercial one; **check the terms before use**: a GPL-3 combination would need this project to relicense (AGENTS.md allows that only as one deliberate change), and the royalty-free terms carry obligations (attribution) | Win32 is the system's; `windows-sys` is MIT or Apache-2.0 |
| Size of a small app | about 5 to 8 MB (glow or wgpu back end, own fonts, own rendering) | about 5 to 10 MB (wgpu) | smaller with its software or femtovg renderer, a few MB | tens of KB to 1 MB: what the launcher is now (0.5 MB with the icon) |
| Look control | immediate mode; full control of colours and shapes, themeable; the result is its own look, not the system's | retained, styleable widgets; strong theming, less ready-made | a declarative design language with its own styling and animations; the best designer workflow of the four | the system's own look by default (what a player expects of a small tool); anything custom is hand-drawn |
| Gamepad navigation | none built in: read the pad (SDL3 is already in the project) and drive focus by hand | none built in; same | focus handling exists for keyboard; the pad is fed by hand | none; the same work, with nothing to help |
| Linux and Steam Deck | yes (X11 and Wayland); good for a touch/pad-sized UI when the widgets are big | yes | yes, including embedded and touch | no: needs its own Linux code; the `Platform` seam already allows a separate one |
| Dependencies and build time | many crates (winit, glow or wgpu, ...); minutes to build; offline after a fetch, as now | many (wgpu stack); long build | its compiler and a build step for the design files | none beyond `windows-sys` |
| Fit to the project's rules (few dependencies, own look from the settings tokens, pad first) | the nearest to the menu's immediate-mode drawing; large | heavier | most polish, licence work first | the lightest, the most work for a library view |

Recommendation: **egui/eframe** for a first window if the owner wants a library and settings in the launcher:
permissive licence, one immediate-mode model like the in-game menu (`ui.md`), a pad is fed from SDL3 the way the menu
does it, Linux and the Deck work, and the launcher's `Platform` seam already keeps it out of the logic. Keep the stage-1
program as it is for the case where the player only wants the game to open (it is 0.5 MB and has no GPU use): the
window would be a second program, or the same one started with a flag, not a reason to enlarge the first. Slint is the
choice if a designer-grade look matters more than licence simplicity and the owner accepts its terms after reading
them; iced fits if the owner prefers Elm-style code. Plain Win32 is right only for a very small window, since a
library list with pad navigation is a lot of hand-built UI. This is a recommendation, not an adoption.

## What was measured

Built with Rust 1.97.1 (`x86_64-pc-windows-gnu`), release profile of `launcher/Cargo.toml`, llvm-windres icon: the
program is 520 KiB (`build/MTF Recomp.exe`, 2026-12-09). 45 tests of the core and 13 of the program pass; the program's
tests run the real launcher against a stand-in game, never the game.

## What would make us revisit it

A platform the Rust toolchain cannot reach as a pinned, offline-buildable dependency; the launcher growing past what
two small crates keep readable (stage 2 may become a third crate); or the owner moving the launcher into the
RecompLauncher's own program, which would make the Windows platform here redundant.
