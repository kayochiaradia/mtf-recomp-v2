# CPU painting for the desktop setup

Decision [0018](../decisions/0018-software-setup-window.md) records the timed comparison.
The following released crates were inspected at the revisions in their package metadata.
All four projects offer MIT or Apache-2.0. The rasterizer in the setup source originated in this project's prototype.

| Source | Release and revision | What was checked |
|---|---|---|
| [egui, epaint, egui-winit and eframe](https://github.com/emilk/egui/tree/21a8dcf42b84f2e8cbdcfd8b2b414488535d0d67) | 0.38.0, `21a8dcf4` | Texture patch order, premultiplied colours, font fallback and CJK breaking, native DPI and AccessKit activation, glow and wgpu presentation requirements. |
| [softbuffer](https://github.com/rust-windowing/softbuffer/tree/d871852faa1137d4615b99b9ad31c3ba80f345b5) | 0.4.8, `d871852f` | Opaque 0RGB frames, GDI and Linux window-system backends, resize before presenting. |
| [dream-soft-render](https://github.com/DreamWeave-MP/dream-soft-render/tree/cc80a368f39fec6b5c6e428bbaa755f252acf83a) | 2.0.0, `cc80a368` | The egui 0.37 adapter and maximum surface pixel count in the published release. |
| [egui_software_backend](https://github.com/DGriffin91/egui_software_backend/tree/0df1a177abe795b5973d89db2b5901fc2c672dae) | 0.0.3, `0df1a177` | The released renderer's types target the egui 0.34 series. |
