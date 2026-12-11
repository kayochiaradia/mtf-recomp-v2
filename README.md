# mtf-recomp-v2

Static recompilation of **Mario Tennis Fever 1.1.1** (Switch 2, program id `0400D4201C6EA000`) to Windows and Linux:
the game's AArch64 code becomes C, a runtime replaces the console (kernel, system services at the IPC boundary, NVN2
over Vulkan), and the game's SM86 shaders become SPIR-V offline. The architecture follows
[mkw-recomp](https://github.com/adriadam10/mkw-recomp) (MIT); see `THIRD_PARTY_NOTICES.md`.

**Status: phase 5a (the NVN2 front end, to the audio service).** `mtf-recomp` runs the lifted `main`, `sdk` and the
game's NRO on its own kernel (threads on six virtual cores, memory, SVCs, the system services the boot reaches at the
IPC boundary, the RomFS and saves). The game starts its graphics on the runtime's NVN2 driver (a null back end: no
window, no GPU work; every graphics call can be captured to a file) and its controllers (a scripted Pro Controller),
then stops when it asks for the audio service `aud:u`, about 0.25 s in, before its first shader or frame
(`docs/dev/game/boot.md`). Windows 64-bit, for x86-64-v3 processors only (AVX2: decision 0016); the Linux runtime
builds and passes its self-tests. Earlier phases gave the reader of the player's copy (`tools/prepare/`), the gate (`tools/gate.py`),
the content guard, the coverage table, the lifter (`recomp/`, `runtime/cpu/`, `tools/cpu/`), the NRO captured at
setup and lifted, the archive `42` and saves. No renderer yet (phase 5c). Documentation: [docs/README.md](docs/README.md).

## Input policy

- Only an **already decrypted dump**: a `.nup` or a folder with `exefs`/`romfs`. No keys, no firmware, no tool that
  decrypts. The console's system fonts are not used: the project ships its own, made from free fonts (decision 0011).
- **Nothing of the game is ever in git.** Everything generated from the player's copy lives in `build/` (ignored).
  `tools/git/check_content.py` enforces it (hook and gate). One exception, by the owner's decision: the shipped
  pipeline list, which holds shader hashes and draw-state numbers only (decision 0015).

## Targets

- Every GPU with Vulkan 1.3: NVIDIA, AMD, Intel and integrated GPUs. DLSS and Reflex are optional extras, never a
  requirement; nothing is claimed as supported on a vendor until it was run on it.
- Windows and Linux from the start, including the Steam Deck (automatic profile that only changes defaults) and an
  AppImage; a `recomplauncher.json` for the RecompLauncher from phase 5, sharing its install folder with our setup.

## Working here

```
uv run python tools/coverage/make.py   # docs/coverage.tsv from build/survey/imports.tsv
uv run python tools/prepare/extract.py GAME  # ExeFS to build/game/<version>/exefs; GAME is the .nup or a folder
uv run python recomp/gen.py --exefs build/game/1.1.1/exefs   # C to build/generated/1.1.1
uv run python tools/prepare/romfs.py   # the RomFS map the boot reads (build/game/1.1.1/romfs)
uv run python tools/build/build.py     # build/bin/avx2/mtf-recomp.exe (needs MTF_CLANG on Windows)
build/bin/avx2/mtf-recomp.exe --timeout 20   # boot to the NRO capture; log in build/logs/
"build/MTF Recomp.exe"   # the launcher (Rust, launcher/): double-click it to play, no command line

uv run python tools/settings/gen.py    # after editing runtime/core/base/cfg_table.toml or assets/strings/
uv run python tools/gate.py            # ruff, tests, content, coverage, doc references, lifter, runtime self-tests
git config core.hooksPath tools/git    # install the content hook
```

Rules for contributors and agents: [AGENTS.md](AGENTS.md). Folder map: `recomp/`, `runtime/`, `sm86/`,
`tools/`, `docs/`, `assets/`, each with its own README. Licence: MIT.
