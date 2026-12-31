<p align="center"><img src="docs/images/logo.png" width="160" alt=""></p>

<h1 align="center">MTF Recomp</h1>

<p align="center"><b>Mario Tennis Fever (Nintendo Switch 2) recompiled to run natively on Windows.</b></p>

<p align="center">
  <a href="https://github.com/kayochiaradia/mtf-recomp-v2/releases/latest"><img src="https://img.shields.io/badge/%E2%AC%87_Download-latest_for_Windows-0078d6?style=for-the-badge&labelColor=1b2740" alt="Download the latest release for Windows"></a>
</p>

<p align="center">
  <a href="https://github.com/kayochiaradia/mtf-recomp-v2/releases"><b>Releases</b></a> ·
  <a href="docs/user/README.md">User guide</a> ·
  <a href="docs/tested/README.md">Test results</a> ·
  <a href="ARCHITECTURE.md">Architecture</a> ·
  <a href="https://github.com/kayochiaradia/mtf-recomp-v2/issues">Issues</a> ·
  <a href="#português-brasil">Português (Brasil)</a>
</p>

An unofficial PC version of **Mario Tennis Fever 1.1.1** (Nintendo Switch 2), made by static recompilation: the game's
own code, read from your copy, is translated to C and compiled on your PC, and a runtime written for this project takes
the console's place (its kernel and services, its graphics over Vulkan, sound, controllers, saves). It is not an
emulator: nothing interprets the console's processor or graphics chip while you play.

> **Unofficial.** This project is not affiliated with, endorsed or sponsored by Nintendo or Camelot Software Planning.
> Mario Tennis, Nintendo Switch, amiibo and every other name and trademark here belong to their owners and are used only
> to say what the project works with. **Nothing of the game is included**: no code, pictures, sounds, keys or
> firmware, here or in a release. You need your own copy of the game.

![The launcher](docs/images/launcher/en-ready.png)

## Where it stands

Version 0.1.0, the first public one: expect problems. What was tried, and on what, is written in
[docs/tested](docs/tested/README.md). In short:

| | State |
|---|---|
| Windows 11, Intel Core i9-11900K, NVIDIA GeForce RTX 5080 | **the only PC it was played on**: Free Play, tournament, Adventure, practice, split screen |
| AMD and Intel graphics cards, integrated graphics, other NVIDIA cards | not tested. It is written to need no more than Vulkan 1.3, but no run proves it |
| Linux, Steam Deck | not tested, and there is **no Linux package**: the runtime builds there and its self-tests ran, the game has never run |
| Controllers | the keyboard and a DualSense (cable and Bluetooth). The others in [the list](docs/user/controllers.md#controller-families) follow their libraries and were not tried |
| Play between PCs (Local Play, LAN Play) | played between two copies of the game on one PC, not yet between two PCs |

If you try it on something in the "not tested" rows, a report of what happened helps, working or not.

## Known problems

- **Below and above 60 fps there are still problems. Play at 60 fps, the default.** Rates above 60 are experimental:
  they apply to matches only, and parts of the game that count steps rather than time may run at the wrong pace. At 30
  the match keeps its speed but moves less smoothly. A PC that cannot hold the chosen rate also goes below it.
- The programs are not signed, so Windows SmartScreen may warn on the first start.
- Online play does not exist: the game runs as an offline console (Local Play and LAN Play work on a home network).

## What you need

- 64-bit Windows 10 or 11 (it was only run on Windows 11).
- A processor with AVX2, FMA and BMI2 (x86-64-v3): Intel Core from 2013, AMD from 2015, every Ryzen. There is no build
  for older ones.
- A graphics card and driver with Vulkan 1.3.
- About 1.5 GB of free space for the installation, 2.5 GB while it is made, besides your copy of the game (about 15 GB
  as a `.nup`), which stays where it is and is read while you play.
- **Your own copy of Mario Tennis Fever 1.1.1, already decrypted**: a `.nup` file, or a folder with `exefs` and `romfs`.
  This project does not decrypt anything, does not ask for keys or firmware, and cannot help you get a copy.

## Install

1. Download the package from this repository's **Releases** page and extract all of it to a folder of its own. Or [build it
   yourself](#build-it-yourself).
2. Open **MTF-Setup.exe**. The programs are not signed, so Windows SmartScreen may ask before the first start.
3. Setup looks for your copy of the game; if it does not find it, drop the file or folder on the window. Choose where to
   install and start.
4. Wait: your PC translates and compiles the game and its shaders. It took about 15 minutes on the PC above; one with
   fewer cores takes longer. You can cancel and go on later.
5. Press **Play**. From then on open **MTF Recomp.exe** in the folder you chose, or its shortcut.

Step by step, with pictures: [Installing](docs/user/installing.md). To update, extract the new package, open its setup
and choose the same folder.

## Playing

Plug in a controller or use the keyboard: **W A S D** move, **L** is A, **K** is B, **I** is X, **J** is Y, **Q**/**E**
are L/ZL, **O**/**U** are R/ZR, **Esc** and **Tab** are + and -. Keys and buttons can be changed.

| Key | |
|---|---|
| **F1** (or + and - together on a controller) | the settings menu, over the game |
| **F10** | the performance monitor |
| **F11** | full screen |

Some of what it does beyond the console:

- **Picture**: 720p to 8K output, FXAA or SMAA, texture filtering, sharper shadows, ambient occlusion.
- **Frame rate**: 60 frames a second by default; up to 240 in matches (experimental), and frame generation, off
  until you turn it on.
- **Upscaling**: DLSS, FSR and XeSS, optional: setup downloads them from their makers if you accept their licences.
- **Controllers**: up to four players, motion, HD rumble, the buttons' icons of your controller.
- **Players on other PCs** of your home network, with the game's own Local Play and LAN Play. There is no online play
  and no connection to Nintendo.
- **Mods**, importing a save from elsewhere, copies of your save, your own amiibo dumps, the menus in 14 languages.

All of it is explained in [docs/user](docs/user/README.md).

## When something goes wrong

The launcher says what happened and **Copy details** copies it. Open an issue with that text, your graphics card and
driver, and what you were doing. Please never attach anything of the game: no files, dumps or captures made with
`--capture`.

## Build it yourself

On Windows, with [uv](https://docs.astral.sh/uv/), Git for Windows, [llvm-mingw](https://github.com/mstorsjo/llvm-mingw)
(UCRT, x86-64), the [Vulkan SDK](https://vulkan.lunarg.com/sdk/home) and [Rust](https://rustup.rs) at the version
`launcher/rust-toolchain.toml` pins. In PowerShell, from the project's folder:

```
$env:MTF_CLANG = "<llvm-mingw>\bin\clang.exe"
uv run python tools/prepare/extract.py "<your .nup or dump folder>"
uv run python tools/prepare/romfs.py
uv run python tools/build/build.py
uv run python tools/release/make_release.py --zip
```

The third-party libraries are downloaded at fixed versions and checked by hash. The first build of the launcher needs
its crates once (`cargo fetch --locked` in `launcher/`; the build says so). The last command makes the package a player
installs from, `build/release/MTF Recomp Setup`, with nothing of the game in it. The versions used and each step:
[docs/dev/setup.md](docs/dev/setup.md).

## Português (Brasil)

Versão não oficial para PC do **Mario Tennis Fever 1.1.1** (Nintendo Switch 2), feita por recompilação estática: o
código do próprio jogo, lido da sua cópia, é traduzido para C e compilado no seu PC. Não é um emulador. **Nada do jogo
vem junto**: você precisa da sua própria cópia, já descriptografada (um arquivo `.nup`, ou uma pasta com `exefs` e
`romfs`). O projeto não descriptografa nada, não pede chaves nem firmware e não ensina a conseguir o jogo. Projeto sem
vínculo com a Nintendo ou a Camelot.

### Problemas conhecidos

- **Abaixo e acima de 60 FPS ainda há falhas. Jogue em 60 FPS, que é o padrão.** Acima de 60 é experimental: vale só
  nas partidas, e partes do jogo que contam passos em vez de tempo podem andar no ritmo errado. Em 30 a partida mantém
  a velocidade, mas o movimento fica menos fluido. Um PC que não sustenta a taxa escolhida também fica abaixo dela.
- Os programas não são assinados: o Windows SmartScreen pode avisar na primeira vez.
- Não há jogo online (Local Play e LAN Play funcionam na rede de casa).

### O que você precisa

- Windows 10 ou 11 de 64 bits (só foi testado no Windows 11).
- Processador com AVX2 (x86-64-v3): Intel Core a partir de 2013, AMD a partir de 2015.
- Placa de vídeo e driver com Vulkan 1.3.
- Cerca de 1,5 GB livres para a instalação (2,5 GB enquanto ela é feita), além da sua cópia do jogo.

### Como instalar

1. Baixe o pacote na página de **Releases** e extraia tudo para uma pasta só dele.
2. Abra o **MTF-Setup.exe**.
3. Aponte para a sua cópia do jogo e escolha onde instalar.
4. Aguarde a preparação (cerca de 15 minutos no PC de teste) e aperte **Jogar**.

### O que foi testado

Só em um PC: Windows 11, Intel Core i9-11900K, NVIDIA GeForce RTX 5080, com teclado e DualSense. Placas AMD e Intel,
Linux, Steam Deck, outros controles e partidas entre dois PCs de verdade não foram testados.

## For contributors

Most of the code and documentation is written by AI coding agents (Claude Code and Codex) under the maintainer's
direction.

Read [AGENTS.md](AGENTS.md) (the rules, for people and for coding agents), [ARCHITECTURE.md](ARCHITECTURE.md) and
[docs](docs/README.md). `uv run python tools/gate.py` must pass before a change is done, and
`git config core.hooksPath tools/git` installs the hook that keeps the game's content out of the repository. One file
derived from runs of the game is versioned, by [decision 0015](docs/decisions/0015-shipped-pipeline-states.md):
`assets/pipeline-states/pipeline-states.txt`, a list of shader hashes and drawing states, with no code or asset in it.

Each folder has its own README: `recomp/` (the code translator), `sm86/` (the shader translator), `runtime/`,
`launcher/` (the launcher and the setup program), `tools/`, `docs/`, `assets/`, `tests/`.

## Credits and licence

MIT ([LICENSE](LICENSE)). The architecture and much of the code follow
[mkw-recomp](https://github.com/adriadam10/mkw-recomp), and through it totk-pc-recomp and LAS Recomp; controllers use
SDL and [RenHDrum](https://github.com/trzz1214/RenHDrum). Everyone whose work is here, with the licences:
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). A release carries the full texts in its `licences` folder.

The MIT licence covers this project's own code. It gives no right to the game, which belongs to its owners.
