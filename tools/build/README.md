# tools/build

(Phase 3) Building the runtime. Reference: [docs/dev/reference/build.md](../../docs/dev/reference/build.md).

| File | What it does |
|---|---|
| `build.py` | The build: regenerates the game's C when stale (`recomp/gen.py`), compiles the runtime and the generated chunks in parallel with cached objects (`build/obj/<target>-avx2[-nogame]/`), keeps the runtime kit, links `build/bin/avx2/mtf-recomp.exe` (or `mtf-recomp-selftest.exe` with `--no-game`) from it, for x86-64-v3, the one level. `--target windows\|linux` (Linux through WSL from Windows), `--jobs`, `--clean`. |
| `objects.py` | The parallel compile with cached objects (`Builder`: one object per source, rebuilt when its source, a header from clang's dependency file or its flags changed; Linux through WSL from Windows). `build.py` and the link-only mode use it. |
| `runtime_kit.py` | (installer I1) The runtime kit, `build/lib/<target>-avx2[-nogame]/`: the runtime's static library `libmtf-runtime.a` (made with the clang's archiver, portable flags only), the game glue's source and the headers it and the generated C include, `kit.json`. [build.md#the-runtime-kit](../../docs/dev/reference/build.md#the-runtime-kit) |
| `link_game.py` | (installer I1) The link-only mode: the game's program from a kit and the generated C alone (`--kit --generated --out`); also the link `build.py` runs. [build.md#the-link-only-mode](../../docs/dev/reference/build.md#the-link-only-mode) |
| `link_check.py` | (installer I1) The gate's check of the link-only mode: a stand-in game linked from a copy of the `-nogame` kit in a temporary folder (a space and `é` in its path), run with `--folders` in each situation of `install-folders.md`. |
| `pgo.py` | The runtime's execution profile (`build.py --pgo-train`, `--pgo-merge`, `--no-pgo`): the flags, the merge into `runtime.proftext` (LLVM's text profile: function names and counters of `runtime/`, nothing of the game). [build.md#the-profile](../../docs/dev/reference/build.md#the-profile) |
| `launcher_exe.py` | Builds the launcher (Rust, `launcher/`) into `build/MTF Recomp.exe and MTF-Setup.exe` with the toolchain `launcher/rust-toolchain.toml` pins, found by path (`MTF_CARGO`, `RUSTUP_HOME`); also the commands of the gate's Rust step. `build.py` calls it at the end of a game build (`--launcher-only` alone). [docs/dev/reference/launcher.md](../../docs/dev/reference/launcher.md) |
| `deps.py` | (phase 5a3) The third-party libraries at pinned versions, built with the project's clang for x86-64-v3: libvpx 1.17.0 (and nasm 2.16.03 on Windows, a build tool), each archive hash-checked; `build.py` calls it. On Linux without nasm, the distribution's libvpx through pkg-config (`build.md#third-party-libraries`) |
| `nro_setup.py` | (phase 4) The NRO's part of a game build: find the captured NRO, capture it with one boot of the NRO-less build when it is missing, lift it into its slot (`nro-module.md#setup-order`). |
| `synth_guest.py` | The self-tests' synthetic guest program: a few AArch64 functions assembled here and lifted by `recomp/gen.py`'s emitter (SVCs, a thread, an event, TLS, direct and indirect calls), so `runtime/tests/test_guest.c` checks lifted code against the kernel without the game. |
| `renhdrum-bt-pulse.patch` | Preserve sub-packet DualSense impacts in the Windows Bluetooth sender. |
| `renhdrum-speaker-pad.patch` | Adds `rh_game_audio_push_for` to RenHDrum's bridge: a sound for one controller's speaker instead of every DualSense's. [input.md](../../docs/dev/reference/input.md#hits-on-the-controllers-speaker) |
