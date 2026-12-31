# 0018. A software-rendered egui setup window

Status: accepted, 2026-12-12. Supersedes [0017](0017-setup-window.md).
The owner chose egui after reviewing the first wizard's controls.

## Question

How can setup use its own visual design on a PC that cannot initialize a graphics API?

## Options weighed

| Path | Evidence |
|---|---|
| eframe 0.38.0 with glow or wgpu | Both require a presentable graphics context or adapter. Even a CPU adapter needs a working implementation of the selected graphics API. The rebuilt release probes measured 6,181,376 and 6,183,424 bytes. Glow reached its first UI frame in 854.6 ms. Forced DX12 CPU selection found Microsoft's Basic Render Driver and reached its first UI frame in 325.8 ms. [Renderer options](https://docs.rs/eframe/0.38.0/eframe/enum.Renderer.html) |
| egui_software_backend 0.0.3 | Permissive MIT/Apache dual licence. Its released adapter depends on egui 0.34. The application's 0.38 meshes and texture patches use different types. [Released adapter](https://docs.rs/egui_software_backend/0.0.3/) |
| dream-soft-render 2.0.0 | MIT/Apache dual licence. Its egui 0.37 adapter measured 3.92 ms at 1280×720 on a synthetic text-heavy wizard. Its surface limit is 921,600 pixels. It refused 1280×800 and 3840×2160 in the same probe. |
| Project CPU triangle painter with softbuffer 0.4.8 | The same 0.37 benchmark measured 2.20, 2.35 and 8.01 ms for raster alone at those sizes, best of 30 frames. Layout and tessellation took another 0.26–0.27 ms. The minimal native 0.38 window probe measured 2,994,176 bytes and reached its first presented frame in 28.4 ms. |

The probe used Windows 11 x64, Core i9-11900K, RTX 5080, driver 32.0.16.2147, 2026-12-12, worktree based on b8addc0. The timing excludes presentation. The comparison uses fresh locked release builds of the interrupted prototype's size probes and benchmark with a sidebar, fourteen paragraphs, a progress bar and buttons. These sizes describe separate minimal programs.

## Choice

Use egui 0.38.0 for layout, text, input and accessibility semantics. winit 0.30.13 owns the native window and egui-winit 0.38.0 translates its input. Our safe Rust painter clips egui's triangles, samples the font and logo textures, and blends into opaque RGB. softbuffer presents that bitmap via Win32 GDI or a shared-memory Linux window surface. No OpenGL, Vulkan or Direct3D device is created by setup. The feature set includes X11 and Wayland. [Presentation backends](https://github.com/rust-windowing/softbuffer)

Use rfd 0.18.0 for file and folder pickers, arboard 3.7.0 for text copying, and png 0.18.1 for the project mark and approval pictures. AccessKit connects native accessibility requests with egui's widget tree. The shared package still needs the runner's Python interpreter. The [notices](../../THIRD_PARTY_NOTICES.md#desktop-setup-and-launcher-dependencies) list the exact cross-platform dependency graph and its licences.

## Revisit when

A supported desktop cannot present the CPU bitmap, its accessibility adapter loses wizard actions, or a maintained CPU painter meets the layout, pixel and frame-time checks with less code.
