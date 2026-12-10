# docs/research

What was read in other projects: source, commit, licence, and what was done with it.

| File | Subject |
|---|---|
| `mkw-recomp-runtime.md` | mkw-recomp's runtime (MIT, 6de36c19): what phase 3 took (platform, dispatch, kernel, memory, loader, the CPU variants), what changed and why; the facts read in Atmosphère, switchbrew, libnx, nxnative and Ryujinx. |
| `atmosphere-ro.md` | (phase 4) Atmosphère's ro and fs results (GPL-2.0: behaviour and values only, the licence note), switchbrew, libnx (layouts), mkw-recomp's graphics path (facts). |
| `mkw-recomp-lifter.md` | mkw-recomp's lifter (MIT, 6de36c19), with its totk-pc-recomp and LAS Recomp origins: what phase 2 took, what changed and why, where its shape was kept. |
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
| `controls-plano-14.md` | (plano-14) Vibration, RenHDrum's integration, the controller applet, our own SDL3: mkw-recomp's plain rumble (MIT, 6de36c19, ported), RenHDrum 0.7.2's integration guide (read; the bridge compiled unchanged); the controller applet: this SDK's client read instruction by instruction, switchbrew, libnx (ISC), Ryujinx (MIT, behaviour), eden (GPL-3.0, one value). |
| `phase9-controls.md` | (phase 9) The controls: switchbrew and this SDK's hid readers, nxnative (Joy-Cons, six-axis: facts), mkw-recomp's motion fusion (MIT, 6de36c19, ported), SDL3 3.4.22 (Zlib: shipped; its drivers read for behaviour), RenHDrum 0.7.2 (MIT OR Apache-2.0: shipped); what was measured. |
