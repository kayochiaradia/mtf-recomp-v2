# launcher

`MTF Recomp.exe`, the program the player double-clicks to open the game (Rust; decision 0014). Reference:
[docs/dev/reference/launcher.md](../docs/dev/reference/launcher.md). Build: `uv run python tools/build/build.py
--launcher-only` (the toolchain and the offline crates: the page's "Building"); checks: gate step 15.

| File | What it is |
|---|---|
| `Cargo.toml`, `Cargo.lock` | The workspace (three crates), the lints, the release profile for size; the locked dependencies. |
| `rust-toolchain.toml` | The Rust version the launcher is built and checked with. |
| `.cargo/config.toml` | Everything cargo makes goes to `build/launcher/`. |
| `rustfmt.toml`, `clippy.toml` | The formatting width and the test exceptions of the lints. |
| `core/` | `mtf-launcher-core`: the logic without an operating system: `install.rs` (layouts, the installation's marker, variants), `cpu.rs` (the processor's level), `command.rs` (the game's command line), `output.rs` (what the game reports), `report.rs` (the messages), `texts.rs` (the texts and the choice of language), `languages.rs` (the languages and their files, written by `tools/settings/gen.py` from `assets/strings/languages.tsv`), `platform.rs` (the seam), `flow.rs` (the whole run). |
| `app/` | `mtf-launcher`: `src/main.rs` (the program), `src/portable.rs` (std alone), `src/windows/` (the Windows platform), `build.rs` and `launcher.rc` (icon, manifest, version), `tests/run.rs` (the program on made-up folders) and `tests/child/` (the stand-in game). |

[setup/](setup/README.md) contains the separate preparation program. Its egui window presents a CPU bitmap and shares its renderer with the approval gallery (decision 0018). The [core](core/README.md) and [app](app/README.md) indexes list the shared and platform code. See [its source index](setup/src/README.md).
`app/src/lib.rs` exports `app/src/windows/setup_job.rs`, the suspended-child job used by setup.
`core/build.rs` divides the shared catalogues at compile time so setup text is linked only by setup.
