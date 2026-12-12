# mtf-setup

`Cargo.toml` declares the setup crate. [src](src/README.md) indexes the engine and window.
The [executable tests](tests/README.md) use a stand-in runner.

The default `window` feature includes the native egui window and software renderer. Headless builds can use `--no-default-features`.
