# Setup: from nothing to the game's boot on this machine

What a developer installs and runs, in order, to get from a fresh checkout to the game running, and to the package a
player installs. To play from a release instead: [Installing](../user/installing.md).
Every step writes under `build/` only; nothing of the game goes into git.

## 1. Requirements

| What | Version used (2026-12-06) | Notes |
|---|---|---|
| 64-bit Windows 10/11 | Windows 11 Pro 26200 | or 64-bit Linux; 32-bit Windows is out of scope (`reference/build.md`) |
| CPU | x86-64-v3 (AVX2, FMA, BMI1/2: Intel Core from 2013, AMD from 2015, every Ryzen) | the one level built, on Windows and Linux; no build runs on an older processor (`reference/build.md#the-cpu-level`, decision 0016) |
| [uv](https://docs.astral.sh/uv/) | 0.12.16 | runs every Python tool with the project's locked dependencies |
| Python | 3.14.7 (through uv) | |
| clang | 23.1.5 (llvm-mingw 20261104, UCRT, x86-64) | set `MTF_CLANG` to its `bin/clang.exe`; on Linux the system clang (18.1.3 tested in WSL Ubuntu 24.04) |
| ruff | 0.17.6 (through uv) | |
| Rust | 1.97.1, the GNU target (`launcher/rust-toolchain.toml`) | the launcher and the setup program; run `cargo fetch --locked` once in `launcher/`, the build itself never downloads crates |
| Git for Windows | any | its bash and perl configure libvpx (`tools/build/deps.py`) |
| Vulkan SDK | 1.4.363.0 | (phase 5b) its libshaderc and SPIRV-Tools translate and validate the shaders; found through `VULKAN_SDK`, `MTF_VULKAN_SDK` or `C:/VulkanSDK/<version>`; on Ubuntu `libshaderc-dev` and `spirv-tools` (`sm86/spirv/sdk.py`) |
| SM86 encoding specification | optional: any `instructions.json` already on the machine | not needed to translate the shaders: every tool decodes with the project's own table (`sm86/table/`). Only the checker that compares the table with a specification (`tools/sm86table/compare.py`, `speed.py`, the gate's step 12 checker, the tests of the specification's reader) uses one, and skips with the reason without it; never downloaded by this project: point at one with `MTF_SM86_SPEC` or `build/sm86/spec-path.txt` (`docs/decisions/0010-sm86-encoding-spec.md`) |
| Disk | about 2 GB for `build/` | measured 2026-12-07 with the two CPU builds the project had then (decision 0016 left one): generated C 500 MB, objects 495 MB, executables 416 MB, the prepared game 295 MB (of which the archive `42`'s index and side file 249 MB, the NRO 25 MB) |
| The game | a decrypted `.nup` or a dump folder of Mario Tennis Fever 1.1.1 | no keys, no firmware (`README.md`, input policy) |

## 2. Prepare the game copy

```
uv run python tools/prepare/extract.py "<path to the .nup or the dump folder>"
uv run python tools/prepare/romfs.py
```

`extract.py` checks the copy (version 1.1.1 by build id, program id, complete) and copies the ExeFS to
`build/game/1.1.1/exefs/` with SHA-256 checks. `romfs.py` builds the RomFS image's metadata and the map of where each
file is (`reference/fs.md#the-romfs-image`); the archive `42` is not copied: its block index and side file are made
once (about 8 s, a 215 MiB side file, `reference/archive-42.md`). Both skip their work when their key is unchanged.

## 3. Lift and build

```
export MTF_CLANG=<llvm-mingw>/bin/clang.exe     # PowerShell: $env:MTF_CLANG = "..."
uv run python tools/build/build.py
```

The build regenerates the C from the ExeFS when it is stale (`recomp/gen.py`, about 9 s), compiles the runtime and
the generated chunks in parallel and links `build/bin/avx2/mtf-recomp.exe` (x86-64-v3, the one level). The first
time, no NRO is captured yet, so the build goes on by itself (`reference/nro-module.md#setup-order`): it boots that
build once until `ldr:ro` captures the NRO (about 0.2 s), lifts the NRO (about 13 s) and builds again with it. It
also has that build read the game's NVN2 driver once (`mtf-recomp --nvn-probe`, 0.2 s,
`reference/nvn-objects.md#the-probe`) and makes the
project's font set into `build/fonts/` (the Noto fonts downloaded once, about 27 s, `reference/fonts.md#rebuild`).
With the NRO: about 97 s cold for one variant on 16 threads, 0.3 s when nothing changed, 0.8 s for one runtime file
(`reference/build.md#measurements`).

## 4. Run

```
build/bin/avx2/mtf-recomp.exe --gpu vulkan
```

The game opens in a window, with the save under `build/save/` (made empty the first time) and the log in `build/logs/`.
From a checkout the shaders are translated as the game asks for them, so the first minutes stutter; an installation has
them made beforehand (below). `--timeout 20` ends the run by itself after 20 s. Without `--gpu vulkan` a checkout
runs without a window or GPU work (the back end of the tests). `reference/build.md#running` lists the exit codes. `build/MTF Recomp.exe` is the launcher.

### As a player's installation

What a player's PC does instead of `build/` (installer I3, `reference/setup-steps.md`): an installation folder made
from this build, prepared by the step runner from the copy, then the installed program.

```
uv run python tools/setup/dev_install.py "D:/test install"
uv run python tools/setup/run.py --install "D:/test install" --game <your copy>
"D:/test install/mtf-recomp.exe" --timeout 20
```

About 11.5 minutes and 1.2 GB (2.2 GB at the peak) on the machine of `reference/setup-steps.md#the-measured-table`.
The folder holds files made from the game: delete it when done.

### The release package

```
uv run python tools/release/make_release.py --zip
```

It needs the Vulkan SDK and a Python that `uv` installed, and makes `build/release/MTF Recomp Setup` and its zip, with
nothing of the game ([the release package](reference/release-package.md)).

## 5. Check everything

```
uv run python tools/gate.py
```

Ruff, the Python tests, the content guard, the coverage table, the doc anchors and the links between pages, the
lifter checks (coverage, differential test, compile check), the runtime's self-tests and the processor refusal,
the NVN procedure list, the dumped shaders when `build/shaders/` holds any (`tools/gfx/shader_stats.py`),
the SDK overrides, the translation of those shaders to SPIR-V (`tools/shaders/translate_all.py --check`, with the
project's own encoding table), and the table's own checks (with a specification on the machine, also its comparison
with it). It needs no game
for the runtime stage; the lifter stage needs the ExeFS of step 2.

## Linux

`tools/build/build.py` runs natively on Linux with the system clang (`--no-game` builds the runtime and the
self-tests; the game's C is not built for Linux yet). From Windows, `--target linux` builds through WSL when WSL can
see the project folder.

The SM86 translator (`sm86/`, `tools/shaders/`) needs no numpy and runs on the system Python: in WSL Ubuntu 24.04
(Python 3.12.3, 2026-12-07) its tests pass but the two that compile (no `libshaderc_shared.so.1`: the package
`libshaderc1` was not installed there), and the 686 dumped shaders decode and translate to GLSL as on Windows (685, one
known gap). Validation there goes through the `spirv-val` program of the package `spirv-tools`, which has no shared
library (`sm86/spirv/validate.py`).
