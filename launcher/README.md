# launcher

`MTF Recomp.exe`, the program the player double-clicks to open the game (Rust; decision 0014). Reference:
[docs/dev/reference/launcher.md](../docs/dev/reference/launcher.md). Build: `uv run python tools/build/build.py
--launcher-only` (the toolchain and the offline crates: the page's "Building"); checks: gate step 15.

| File | What it is |
|---|---|
| `Cargo.toml`, `Cargo.lock` | The workspace (four crates), the lints, the release profile for size; the locked dependencies. |
| `rust-toolchain.toml` | The Rust version the launcher is built and checked with. |
| `.cargo/config.toml` | Everything cargo makes goes to `build/launcher/`. |
| `rustfmt.toml`, `clippy.toml` | The formatting width and the test exceptions of the lints. |
| `core/` | `mtf-launcher-core`: the logic without an operating system: `install.rs` (layouts, the installation's marker, variants), `cpu.rs` (the processor's level), `neural_model.rs` (puts the player's DLSS 5 file where the game looks for it), `command.rs` (the game's command line), `output.rs` (what the game reports), `report.rs` (the messages), `texts.rs` (the texts and the choice of language), `languages.rs` (the languages and their files, written by `tools/settings/gen.py` from `assets/strings/languages.tsv`), `platform.rs` (the seam), `flow.rs` (the arguments and the direct start), `home.rs` (the window's state), `settings.rs` (the settings file's values and which rows show), `rows.rs` (the rows, written by `tools/settings/gen.py`), `toml_lines.rs` (changes one line of the file), `facts.rs` (what the PC has), `folders.rs` (settings, saves and logs), `save_import.rs` (a save from elsewhere made the player's), `mods.rs` (the mods folder), `steam.rs` (the entry in Steam's list), `zip.rs` (one inside a `.zip`). |
| `ui/` | `mtf-ui`: what the launcher's and the setup's windows share ([its index](ui/README.md)). |
| `app/` | `mtf-launcher`: `src/main.rs` (the program), `src/home/` (its window), `src/portable.rs` (std alone), `src/windows/` (the Windows platform), `build.rs` and `launcher.rc` (icon, manifest, version), `tests/run.rs` (the program on made-up folders) and `tests/child/` (the stand-in game). |

[setup/](setup/README.md) contains the separate preparation program. Its egui window presents a CPU bitmap and shares its renderer with the approval gallery (decision 0018). The [core](core/README.md) and [app](app/README.md) indexes list the shared and platform code. See [its source index](setup/src/README.md).
`app/src/lib.rs` exports `app/src/windows/setup_job.rs`, the suspended-child job used by setup.
`core/build.rs` divides the shared catalogues at compile time so setup text is linked only by setup.
