# mtf-ui

What the launcher's and the setup's windows share (`docs/dev/reference/launcher.md#the-shared-look`). `Cargo.toml`
declares the crate; in `src/`:

- `lib.rs` lists the modules and the crate's error.
- `appearance.rs` has the palette, and loads the packaged fonts and the project mark.
- `controls.rs` paints the keyboard-operable controls and breaks text into lines.
- `raster.rs` rasterizes egui meshes into opaque RGB pixels.
- `desktop.rs` runs a native window for a `Client`: frames, input, repaint deadlines, messages from other threads.
- `picture.rs` draws a window's contents into a PNG without opening one.
- `check.rs` checks a drawn frame's layout for the tests.
