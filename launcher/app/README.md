# Launcher executable

- `Cargo.toml` declares the launcher and its test child.
- `build.rs` compiles the Windows resources from `launcher.rc`.
- [src](src/README.md) contains the entry point and portable platform.
- `tests/run.rs` exercises the launcher with the stand-in program in `tests/child/main.rs`.
