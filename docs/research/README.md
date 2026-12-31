# docs/research

What was read in other projects: source, commit, licence, and what was done with it.

| File | Subject |
|---|---|
| [match-frame-rate-20261222.md](match-frame-rate-20261222.md) | The match at 30, 60 and above: what limited it, before and after, what was left out |
| [reference-updates-20261222.md](reference-updates-20261222.md) | Five renderers' changes from 12 to 22 December: what was taken, refused and left open |
| [rendering-performance-20261217.md](rendering-performance-20261217.md) | Five renderers, measured court entry stalls, pipeline warm-up and remaining graphics work |
| [court-entry-and-occlusion.md](court-entry-and-occlusion.md) | Current texture indexing, fast linking and ambient occlusion techniques compared with the measured first court visit |
| [hardware-review.md](hardware-review.md) | Hardware portability, the 42 reports in the other MTF repository, Linux setup and graphics comparisons |
| [runtime-review.md](runtime-review.md) | Save recovery, replay checks, controller scripts, shader preparation and the court entry timing review |
| [window-and-input.md](window-and-input.md) | Windows message dispatch, Vulkan presentation and input sampling in the old project, Longshot, MKW and TOTK |
| `mkw-recomp-runtime.md` | mkw-recomp's runtime (MIT, 6de36c19): what phase 3 took (platform, dispatch, kernel, memory, loader, the CPU variants, since reduced to one level by decision 0016), what changed and why; the facts read in Atmosphère, switchbrew, libnx, nxnative and Ryujinx. |
| `atmosphere-ro.md` | (phase 4) Atmosphère's ro and fs results (GPL-2.0: behaviour and values only, the licence note), switchbrew, libnx (layouts), mkw-recomp's graphics path (facts). |
| `mkw-recomp-lifter.md` | mkw-recomp's lifter (MIT, 6de36c19), with its totk-pc-recomp and LAS Recomp origins: what phase 2 took, what changed and why, where its shape was kept. |
| `lifter-speed-references.md` | Plano 4, lote 1: the speed changes of the generated code ported from totk-pc-recomp and mkw-recomp (MIT), commit by commit: what was read, taken and changed, and the result; 1.8 kept, the rest measured and removed. |
| `mkw-recomp-graphics.md` | (phase 5a) mkw-recomp's graphics (MIT, 6de36c19), with its d2r_gfx, deko3d and h1k421 origins: what was ported, what was written new and why; the facts read in nxnative and switchbrew. |
| `nxnative-movies-and-cra.md` | (phase 5a3) nxnative (movies, the archive `42`'s format and packing, the shader count, the route to the menu: facts), mkw-recomp's `ov_codec.c` (MIT, read, not ported), Longshot (GPL-3: facts only), libvpx. |
| `audio-fonts-references.md` | (phase 5a2) mkw-recomp's audio (MIT, read, not ported), nxnative (fonts, audio, display resolution), Longshot (GPL-3: facts about the game only: its movies, its font answer), mesosphère (transfer memory), Ryujinx (the renderer manager), WASAPI and PulseAudio documentation. |
| `mkw-recomp-sm86.md` | (phase 5b) mkw-recomp's SM86 translator (MIT, 6de36c19) with its nvsass-disassembler and SavageWindRecomp origins: what was ported, split or written new; the facts read in Ryujinx 1.3.2, Mesa NAK and nxnative (the BNSH layout, its key and count, the compute c0 handles); NVIDIA's EULA for decision 0010. |
| `mesa-nak-sm86.md` | The own SM86 encoding table's sources: Mesa NAK and nouveau's GV100 emitter (MIT, fec8830e), nxnative's shader facts (MIT, d7a32c04; three rows still cite it) and their provenance, the game's own words as a source, the pinned files and hashes, what was not used and why. |
| `sampling-profilers.md` | The sampling profilers of totk-pc-recomp (MIT, 3e8137f) and mkw-recomp (MIT, 97364a25): stopping, copying and unwinding a thread's stack, the idle rule, slow frames; what `--prof` took and what changed (the thread list, one binary file, names afterwards). |
| `hardware-use.md` | How mkw-recomp (MIT), nxnative (facts) and the old project's notes handle RAM, GPU memory and CPU; Windows and Vulkan facts on releasing pages; what was taken. |
| `vulkan-backend-5c.md` | (phase 5c) mkw-recomp (IABS, ASTC, pool import: MIT, 6de36c19), nxnative (this game's renderer, sRGB pairs: facts), the old project's pictures, notes and translator patches (consulted only), each checked against a measurement here. |
| `own-fonts.md` | The project's own font set (decision 0011): Noto Sans 2.015 and Noto Sans CJK 2.004 (OFL-1.1, pinned), fontTools and skia-pathops, nxnative's font-engine facts, the old project's font tool (consulted only), the facts read about the console's fonts (no outline or table taken), the game's font engines measured. |
| `longshot-settings.md` | (plano-7 M1) The settings table: Longshot (GPL-3, local main 802ab11: ideas only: keys by id, every text in every language checked, the launcher's settings as the menu's rows, rows as data, a developers' tab), the RecompLauncher's schema, other recompilations' launcher files. |
| `longshot-menu-style.md` | (plano-50) The settings menu's look: Longshot's menu (GPL-3, 8935f03f: measures, colours and behaviour as facts, no code, font or picture), what differs here and why. |
| `perf-monitor-mk8dx.md` | The performance monitor: MK8DX's monitor (GPL-3, 823045a: behaviour only), its derivation from Longshot's FPS counter (GPL-3, opened only to decide it) and SavageWindRecomp's sampling (MIT, not read); what was taken (the modes, F10, the corners) and what was written anew. Its layout was replaced on 2026-12-09 by Longshot's (`perf-monitor-longshot.md`). |
| `perf-monitor-longshot.md` | The performance monitor's layout (2026-12-09): Longshot's FPS counter (GPL-3, 802ab11: read as the specification, layout facts only, no code) element by element, whether v2's matches and why not, what v2 does not measure and what it would take. |
| `pipelines-ahead.md` | (plano-8 batch A) mkw-recomp (MIT, 67e85335) and totk-pc-recomp (MIT, 1657c6b): the pipeline cache saved during the run, the key list and the prewarm, what was taken and what differs; a draw's state sent when changed, driver banks built when read and a program's shaders kept between draws: measured, removed; descriptor sets reused: 2.9-13.7 % of draws, not done. Longshot not opened. |
| `pipeline-states-longshot.md` | The shipped pipeline list (decision 0015): Longshot's pipeline state lists (GPL-3, 8fd3b3b: ideas only, its README and its scripts' descriptions read): lists in the repository merged and made ahead at the first start, runs that do not list what shipped, compute records; what was taken, and a sorted text file instead of binary lists. |
| `shader-pack.md` | (plano-15 and plano-21 batch S1) mkw-recomp (MIT, 8bd338a): the shader pack, its checks and the preload at the start; what was taken (the single file, the sorted index, valid only while the folder agrees), what differs (a binary interface record instead of JSON, sizes instead of folder time, a whole-file read, threads by machine) and why. Longshot and Recompia (GPL) not opened. |
| `pool-mirrors-old-and-totk.md` | (plano-27 leads a and b) The old project (MIT, cf470a7: consulted only) and totk-pc-recomp (MIT, 1657c6b): how the old project fills pool mirrors without importing host memory and makes them ahead, its frozen regions; totk's mirror, staged-sync, freezing, heap and recorder commits against both projects; why a `VirtualQuery` costs milliseconds here. Nothing ported. |
| `court-texture-loading.md` | When Longshot and mkw-recomp prepare textures, and how much advance notice the MTF practice court gives the renderer. |
| `controls-plano-14.md` | (plano-14) Vibration, RenHDrum's integration, the controller applet, our own SDL3: mkw-recomp's plain rumble (MIT, 6de36c19, ported), RenHDrum 0.7.2's integration guide (read; the bridge compiled unchanged); the controller applet: this SDK's client read instruction by instruction, switchbrew, libnx (ISC), Ryujinx (MIT, behaviour), eden (GPL-3.0, one value); SDL3 built with libusb 1.0.29 (LGPL-2.1: a separate DLL, the licence reading). |
| `renhdrum-0.9.1.md` | RenHDrum 0.9.1 (MIT OR Apache-2.0, 6a80e889: shipped): what changed since 0.8.0, its integration checklist against this runtime, each feature used, possible or not in this game. |
| `phase9-controls.md` | (phase 9) The controls: switchbrew and this SDK's hid readers, nxnative (Joy-Cons, six-axis: facts), mkw-recomp's motion fusion (MIT, 6de36c19, ported), SDL3 3.4.22 (Zlib: shipped; its drivers read for behaviour), RenHDrum 0.7.2 (MIT OR Apache-2.0: shipped); what was measured. |
| `present-modes.md` | Present modes: what mkw-recomp (MIT, 97364a25), totk-pc-recomp (MIT, 1657c6b4), mk8-pc-recomp (1c2f403), Longshot (GPL-3, 802ab11: reasons only) and the old project (cf470a7a) default to and why; FIFO, mailbox and immediate against v2's own 60 Hz clock at 60 to 165 Hz and VRR; power; the Steam Deck under gamescope; what v2 measured. |
| `network-base.md` | (batch E stage 1) the network base services: switchbrew's pages, this SDK's own `HandleNetworkRequestErrorResult`, Recompia's result values (GPL-3: five numbers, no code), Ryujinx's result files (MIT, not fetchable), nxnative (facts); nothing copied. |
| `ngx-vulkan.md` | DLSS release pin, driver ABI differences and facts used from the earlier integration. |
| `fidelityfx-vulkan.md` | AMD 2.4.0 descriptor checks, version selection, library provenance and synthetic-test evidence. |
| `setup-software-painter.md` | Desktop presentation and CPU painter sources for the setup window. |
| `references-20261229.md` | What the reference projects gained by 2026-12-29: what was taken, confirmed or left. |
| `vulkan-latency.md` | Vulkan driver pacing contracts and the earlier Reflex measurement. |
| `fps-auto-and-deferred-destruction.md` | mkw-recomp (MIT): `fps_auto.c` (8bd338a and the fixes 8ca3cf09, 8d0df871, 86a6e6e8) and `vk_mem_upload.c`'s `vk_defer_*` (97364a25): rule by rule what the policy of `game-speed = realtime` and `vk_retire.c` took, what differs and why, what was not taken. |

### SMAA on the presented picture

[DKB's SMAA integration](https://github.com/Lucas-blip-png/dkb-pc-recomp/blob/729d5876b8ee46ecade7acff3f3ee7d5f9e3f689/runtime/vk_smaa.c)
offers the Low, Medium and High presets on the scaled game image. This project uses the same three presets
from [SMAA 1x](https://github.com/iryoku/smaa/tree/71c806a838bdd7d517df19192a20f0c61b3ca29d) (MIT),
with compute passes on the composed crop shared by the screenshot and window paths.
