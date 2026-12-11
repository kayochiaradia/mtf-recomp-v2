# tools/build

(Phase 3) Building the runtime. Reference: [docs/dev/reference/build.md](../../docs/dev/reference/build.md).

| File | What it does |
|---|---|
| `build.py` | The build: regenerates the game's C when stale (`recomp/gen.py`), compiles the runtime and the generated chunks in parallel with cached objects (`build/obj/<target>-<variant>[-nogame]/`), keeps the runtime kit, links `build/bin/<variant>/mtf-recomp.exe` (or `mtf-recomp-selftest.exe` with `--no-game`) from it. `--variant auto\|avx2\|noavx2\|both`, `--target windows\|linux` (Linux through WSL from Windows), `--jobs`, `--clean`. |
| `objects.py` | The parallel compile with cached objects (`Builder`: one object per source, rebuilt when its source, a header from clang's dependency file or its flags changed; Linux through WSL from Windows). `build.py` and the link-only mode use it. |
| `runtime_kit.py` | (installer I1) The runtime kit of a variant, `build/lib/<target>-<variant>[-nogame]/`: the runtime's static library `libmtf-runtime.a` (made with the clang's archiver, portable flags only), the game glue's source and the headers it and the generated C include, `kit.json`. [build.md#the-runtime-kit](../../docs/dev/reference/build.md#the-runtime-kit) |
| `link_game.py` | (installer I1) The link-only mode: the game's program from a kit and the generated C alone (`--kit --generated --out`); also the link `build.py` runs. [build.md#the-link-only-mode](../../docs/dev/reference/build.md#the-link-only-mode) |
| `link_check.py` | (installer I1) The gate's check of the link-only mode: a stand-in game linked from a copy of the `-nogame` kit in a temporary folder (a space and `é` in its path), run with `--folders` in each situation of `install-folders.md`. |
| `launcher_exe.py` | Builds the launcher (Rust, `launcher/`) into `build/MTF Recomp.exe` with the toolchain `launcher/rust-toolchain.toml` pins, found by path (`MTF_CARGO`, `RUSTUP_HOME`); also the commands of the gate's Rust step. `build.py` calls it at the end of a game build (`--launcher-only` alone). [docs/dev/reference/launcher.md](../../docs/dev/reference/launcher.md) |
| `deps.py` | (phase 5a3) The third-party libraries at pinned versions, built with the project's clang once per CPU variant: libvpx 1.17.0 (and nasm 2.16.03 on Windows, a build tool), each archive hash-checked; `build.py` calls it. On Linux without nasm, the distribution's libvpx through pkg-config (`build.md#third-party-libraries`) |
| `nro_setup.py` | (phase 4) The NRO's part of a game build: find the captured NRO, capture it with one boot of the NRO-less build when it is missing, lift it into its slot (`nro-module.md#setup-order`). |
| `synth_guest.py` | The self-tests' synthetic guest program: a few AArch64 functions assembled here and lifted by `recomp/gen.py`'s emitter (SVCs, a thread, an event, TLS, direct and indirect calls), so `runtime/tests/test_guest.c` checks lifted code against the kernel without the game. |
