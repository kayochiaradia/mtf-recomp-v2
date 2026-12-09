# tools/build

(Phase 3) Building the runtime. Reference: [docs/dev/reference/build.md](../../docs/dev/reference/build.md).

| File | What it does |
|---|---|
| `build.py` | The build: regenerates the game's C when stale (`recomp/gen.py`), compiles the runtime and the generated chunks in parallel with cached objects (`build/obj/<target>-<variant>[-nogame]/`), links `build/bin/<variant>/mtf-recomp.exe` (or `mtf-recomp-selftest.exe` with `--no-game`). `--variant auto\|avx2\|noavx2\|both`, `--target windows\|linux` (Linux through WSL from Windows), `--jobs`, `--clean`. |
| `launcher_exe.py` | Builds the launcher (Rust, `launcher/`) into `build/MTF Recomp.exe` with the toolchain `launcher/rust-toolchain.toml` pins, found by path (`MTF_CARGO`, `RUSTUP_HOME`); also the commands of the gate's Rust step. `build.py` calls it at the end of a game build (`--launcher-only` alone). [docs/dev/reference/launcher.md](../../docs/dev/reference/launcher.md) |
| `deps.py` | (phase 5a3) The third-party libraries at pinned versions, built with the project's clang once per CPU variant: libvpx 1.17.0 (and nasm 2.16.03 on Windows, a build tool), each archive hash-checked; `build.py` calls it. On Linux without nasm, the distribution's libvpx through pkg-config (`build.md#third-party-libraries`) |
| `nro_setup.py` | (phase 4) The NRO's part of a game build: find the captured NRO, capture it with one boot of the NRO-less build when it is missing, lift it into its slot (`nro-module.md#setup-order`). |
| `synth_guest.py` | The self-tests' synthetic guest program: a few AArch64 functions assembled here and lifted by `recomp/gen.py`'s emitter (SVCs, a thread, an event, TLS, direct and indirect calls), so `runtime/tests/test_guest.c` checks lifted code against the kernel without the game. |
