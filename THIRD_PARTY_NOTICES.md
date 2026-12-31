# Third-party notices

MTF Recomp is an unofficial project, not affiliated with, endorsed or sponsored by Nintendo or Camelot Software
Planning. Mario Tennis, Nintendo Switch, amiibo and the other names and trademarks belong to their owners. Nothing of
the game is included, in the repository or in a release.

Code and structure taken from other projects. Only what was actually adapted is listed; nothing is copied verbatim
unless the row says so. GPL projects (Longshot and others) and nxnative are read for ideas and facts only: no code.

Where the licence texts are: a release has them in its `licences` folder, one folder per component, and the Rust crates'
in `licences/rust-crates.txt` (`tools/release/licences.py` collects them from the sources the build uses;
[what is there](docs/dev/reference/release-package.md#the-licence-texts)). Of a row that says MIT and names no text, the
permission notice is the one in `LICENSE`, under the copyright line the row gives.

| Component | Source | Commit | Licence | Our files that adapt it |
|---|---|---|---|---|
| mkw-recomp: project rules, hook that keeps game content out of git, project layout | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `AGENTS.md` (rules adapted from its `AGENTS.md` / `CONTRIBUTING.md`), `tools/git/check_content.py` and `tools/git/pre-commit` (rewritten from its `tools/git/pre-commit`: blocked-extension list and intent), `pyproject.toml` and `.gitignore` (ruff settings and ignore list adapted), `.gitattributes`, the folder layout and READMEs of `recomp/`, `runtime/`, `sm86/`, `tools/`, `docs/` |
| mkw-recomp: `.nup` reader and packer (package layout, layering of titles, zstd long-window reading, resumable extraction idea, `pack` for synthetic packages) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `tools/prepare/nup.py` (from its `tools/prepare/nup.py` and the layout notes of `runtime/sdk/fs/nup.c`; rewritten: bounds checks, entry hashes, truncation errors, block census, two titles with one id) |
| mkw-recomp: game copy search and check (exefs/romfs folder search up to two levels, build id check order) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `tools/prepare/gamesource.py` (from its `tools/prepare/gamesource.py` and `finddumps.py`; update folders, refusals and RomFS checks are new) |
| mkw-recomp: version table keyed by build id | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `recomp/versions.py` (from its `recomp/versions.py`; full build ids, `main` and `sdk` must agree) |
| mkw-recomp: check sustained overload before lowering 30 fps (#1260), reduce feedback checks per draw (#1250) | https://github.com/adriadam10/mkw-recomp | 7c02ae7d748543c5fb6347b751435aebb3c190b2, 1048d75b029afcdd4aebf573dcda4a3079c8fa34 | MIT (Copyright (c) 2026 Adrià) | Ideas implemented locally in `runtime/core/base/step_policy.c` (pairs of steps) and `runtime/gfx/vk/vk_exec_bind.c` (active colour targets) |
| mkw-recomp: the game in Steam's list of non-Steam games (file format, the fields of an entry, its number, the library's pictures) | https://github.com/adriadam10/mkw-recomp | d44ba7142701100711ec2c9bb791409c404ea504 | MIT (Copyright (c) 2026 Adrià) | `launcher/core/src/steam.rs` (from its `tools/prepare/steam.py`, rewritten in Rust: texts kept byte for byte, a moved installation found by its missing program) |
| mkw-recomp: the automatic frame-rate policy (rules and numbers: step up on lost game time with the median of the last frames past a margin, step down when 2 s fit with a margin, the hold after a step up doubling on ping-pong, stalls after fitting frames not counted). Since 2026-12-20 also the fixes of three later commits to the same file, as rules: one frame's part of the lost time capped (8ca3cf09, #922), the timed trial of the next faster interval below 30 only where a faster one held 5 s (8d0df871, #655), the trial's first half second not judged (86a6e6e8, #1013); the idea of 8ca3cf09's `fps_auto_cap` (a load's frames kept out of the race's controller) done here by a policy of its own for the steps outside the match | https://github.com/adriadam10/mkw-recomp | 8bd338a45dbf8df1645397f0fa403c5ed8fa1c6e; 8ca3cf09a5c244c51f8f3acaa4d8d3c4443f0a34, 8d0df871c6a79211f93892b1a5e362d008927c5c, 86a6e6e87695049e2c1e75236b204f572d27bfee | MIT (Copyright (c) 2026 Adrià) | `runtime/core/base/step_policy.c` (from its `runtime/core/boot/fps_auto.c`; rewritten for this game's ladder of steps between pictures, its own history rings and step clock), `runtime/core/base/step_limiter.c` (the two policies) |
| mkw-recomp: NSO loader (itself adapted by mkw-recomp from LAS Recomp `tools/nso.py` @ da35b83, MIT, Copyright (c) 2026 Peiikai) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià; LAS Recomp part Copyright (c) 2026 Peiikai) | `recomp/nso.py` (from its `recomp/nso.py`: header, segments, MOD0, dynamic symbols; the pure Python lz4 block decoder, segment hash check and errors are new) |
| mkw-recomp: the lifter and generator (phase 2; itself from totk-pc-recomp and LAS Recomp, rows below) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià), `recomp/LICENSE.mkw-recomp` | adapted: `recomp/lifter.py`, `recomp/gen.py`, `recomp/module.py`, `recomp/layout.py`, `recomp/patches.py`, `recomp/branches.py` (the branch decoder of its `gen.py`), `runtime/cpu/cpu.h`, `runtime/cpu/dispatch.h`; copied with the changed lines marked `mtf-recomp-v2:`: `recomp/simd_c.py`, `recomp/flags.py`, `recomp/regs.py`, `recomp/jumptables.py`, `runtime/cpu/simd.h`, `runtime/cpu/simd_fp.h`, `runtime/cpu/fma.c`. What changed: `docs/research/mkw-recomp-lifter.md` |
| mkw-recomp: the differential test's method (generated cases built into a library, Unicorn at the same addresses, the Arm pseudocode where Unicorn is wrong) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `tools/cpu/lift_diff.py` (rewritten: case table, whole-generator path, vector registers, flags through `cset`, MTE reference) |
| totk-pc-recomp: lifter, `simd_c.py`, `runtime/cpu` (through mkw-recomp) | totk-pc-recomp | c3b9a4e | MIT (Copyright (c) 2026 Valiantsin Dzerakh), `recomp/LICENSE.totk-pc-recomp` | the same files as the mkw-recomp lifter row |
| LAS Recomp: lifter, generator, function seeds and `.eh_frame_hdr` reader, `simd_c.py`, `runtime/cpu` headers (through totk-pc-recomp and mkw-recomp) | LAS Recomp | da35b83 | MIT (Copyright (c) 2026 Peiikai) | `recomp/lifter.py`, `recomp/gen.py`, `recomp/module.py`, `recomp/simd_c.py`, `runtime/cpu/cpu.h`, `runtime/cpu/simd.h`, `runtime/cpu/simd_fp.h` |
| mkw-recomp: the runtime's platform layer (phase 3: one header, one implementation per OS; fixed-address reservations committed later; SRW locks, QPC time, a high-resolution waitable timer, a vectored fault handler on Windows) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | adapted: `runtime/platform/platform.h`; written after its files (same choices, our code): `runtime/platform/win32/plat_win32.c`, `plat_win32_mem.c`, `plat_win32_file.c`, `runtime/platform/linux/plat_linux.c`, `plat_linux_mem.c`, `plat_linux_file.c`. What changed: `docs/research/mkw-recomp-runtime.md` |
| mkw-recomp: dispatch, host functions, guest setjmp/longjmp (phase 3; from totk-pc-recomp, MIT) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià), `recomp/LICENSE.mkw-recomp`; totk-pc-recomp MIT (Copyright (c) 2026 Valiantsin Dzerakh) | `runtime/cpu/dispatch.c`, `runtime/cpu/hostfn.c`, `runtime/cpu/sjlj.c` (adapted: one table per range of adjacent modules, the compiler's `__builtin_setjmp` instead of its assembly) |
| mkw-recomp: kernel (phase 3: SVC register mapping, GetInfo, Break, handles, events, threads on virtual cores, the synchronization SVCs; its kernel itself from totk-pc-recomp and MacNativeGames, MIT) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià); its sources MIT | `runtime/core/kernel/svc.c`, `kern_object.c`, `kern_thread.c`, `kern_sync.c` (adapted; semantics checked against Atmosphère's mesosphere, read for behaviour only) |
| mkw-recomp: memory (phase 3: one reservation per region, the heap in place, stacks moved by copy, physical memory against the pool, QueryMemory from the books, GetInfo's memory ids; itself from MacNativeGames' totk `services.c`/`loader.c` @ b75be8c and LAS Recomp's `main.c`, MIT) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià); its sources MIT | `runtime/core/memory/mem.c` |
| mkw-recomp: loader and boot (phase 3: NSO header fields, MOD0 and dynamic tags, relocation types, RELR, the resolve order, `nn::init::Start` with rtld's three callbacks, module initializers in load order; its loader from MacNativeGames and LAS Recomp, MIT) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià); its sources MIT | `runtime/core/loader/nso.c`, `runtime/core/loader/link.c`, `runtime/core/boot/boot.c` |
| mkw-recomp: the build's x86-64-v3 flags (its x86-64-v2 variant and software `fma` were taken too, and removed by decision 0016) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `tools/build/build.py`, `tools/cpu/toolchain.py` (`MARCH`) |
| mkw-recomp: the generated code at `-O1` without LLVM's optional module passes (`LIGHT_PASSES`, its probe) and every `cpu.h` helper `always_inline` (plano 4, item 1.8; the idea is Longshot's, GPL-3.0, idea only) | https://github.com/adriadam10/mkw-recomp | f3ed6911303e02ca9222315a88d9f609c296f6be | MIT (Copyright (c) 2026 Adrià), `recomp/LICENSE.mkw-recomp` | `tools/cpu/toolchain.py` (`LIGHT_PASSES`, the code option `light-passes`), `runtime/cpu/cpu.h` (`CPU_FL`). What changed: `docs/research/lifter-speed-references.md` |
| mkw-recomp: deferred destruction (each object let go kept with the submission that may still use it and destroyed when it completes, instead of a wait for the GPU: its `vk_defer_image`, `vk_defer_view`, `vk_defer_buffer`, `vk_defer_call`), idea and shape, our code | https://github.com/adriadam10/mkw-recomp | 97364a250b653bbfb0e747d75cedef3d0c3b2346 | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_retire.c` (from its `runtime/gfx/vk/mem/vk_mem_upload.c`: one kind of entry, a call; collected on this tree's completion thread). What changed: `docs/dev/reference/vk-memory.md#objects-let-go-during-a-job` |
| mkw-recomp: NVN2 graphics (phase 5a): the program key and the code trim, the null back end's list of CPU-visible effects, host command recordings named by a handle, the window's present pacing, the NVN2 mapping request layout and texture storage class, the driver survey's table shape, the NVN1 device-information values | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | ported: `runtime/gfx/nvn/nvn_shader.c` (key and trim, from its `runtime/gfx/nvn/procs/nvn2.c`); data: `tools/survey/nvn_driver.py` (the NVN1 values of its `tools/gpu/nvn1_devinfo.txt`); ideas and facts, our code: `runtime/gfx/backend/gfx_null.c` (its `runtime/gfx/nvn/host/gfx_null.c`), `runtime/gfx/nvn/nvn_cmdbuf.c` (its `runtime/gfx/nvn/api/nvn_api_cmd.c`), `runtime/gfx/nvn/nvn_window.c` (its `api/nvn_api_obj.c` pacing), `runtime/gfx/nvn/nvn_pool.c` and `nvn_texture.c` (its `api/nvn_api.h`), `tools/survey/nvn_driver.py` (its `tools/gpu/nvn2_procs.py`). What was taken: `docs/research/mkw-recomp-graphics.md` |
| NVN texture layout: block-linear storage size, alignment and level offsets (mkw-recomp `runtime/gfx/nvn/tex/nvn_tex.c` @ 6de36c19, MIT, Copyright (c) 2026 Adrià; from MacNativeGames d2r_gfx `gfx/nvn/nvn_tex.c` @ b75be8cf, MIT, Copyright (c) 2026 jhaizhou; based on deko3d `source/dk_image.cpp`) | https://github.com/adriadam10/mkw-recomp; MacNativeGames d2r_gfx; deko3d (fincs) | 6de36c19aea8e8818a0b20ae403e7e72a40a162a; b75be8cf | MIT (mkw-recomp, d2r_gfx); zlib (deko3d, Copyright (C) 2018-2020 fincs: its notice is kept in the file) | `runtime/gfx/nvn/nvn_layout.c`, `nvn_layout.h` (ported: our names, the minimal-layout comparison always on, the packaged layout from the driver's builder field) |
| h1k421 `nvn.h`: NVN types and signatures reconstructed from Darksiders II's DWARF information (through mkw-recomp `runtime/gfx/nvn/procs/nvn.h` @ 6de36c19) | h1k421, via https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2020 h1k421; the notice is in the file) | `runtime/gfx/nvn/nvn.h` (copied unchanged) |
| libvpx 1.17.0: the VP9 decoder behind `VideoDecoder` (phase 5a3, decision 0009), linked statically, built from its release source by `tools/build/deps.py` (Linux without nasm: the distribution's libvpx) | https://github.com/webmproject/libvpx | tag v1.17.0 (archive sha256 1020f184046187baa2985dbde38e0691f49c44088bca7a1842b0236c6081dc0a) | BSD-3-Clause (Copyright (c) 2010, The WebM Project authors) and Google's additional patent grant (its `PATENTS`); a binary release carries its `LICENSE`, `PATENTS` and `AUTHORS` | linked, not copied: `runtime/video/vdec_vpx.c` calls its public API (`vpx/vpx_decoder.h`, `vpx/vp8dx.h`); no libvpx source is in the tree |
| nasm 2.16.03: assembles libvpx's `.asm` files on Windows (a build tool, fetched with its archive's hash; nothing of it is linked) | https://www.nasm.us | 2.16.03 | BSD-2-Clause | `tools/build/deps.py` (fetched into `build/deps/tools`) |
| mkw-recomp: the SM86 translator (phase 5b: the program and its header, the flow structuring and its simulation, the GLSL back end, libshaderc in-process) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià), `recomp/LICENSE.mkw-recomp` | ported: `sm86/front/program.py`, `flow.py`, `flow_sim.py` (its `sm86/translate/frontend/`), `sm86/glsl/alu.py`, `mem.py`, `tex.py`, `thread.py`, `common.py`, `subroutines.py` (its `sm86/translate/glsl/`, same names), `sm86/glsl/builder.py` and `translate.py` (split from its `core.py`), `sm86/glsl/head.py` (in part), `sm86/glsl/attrs.py` (IPA from its `mem.py`), `sm86/spirv/shaderc.py` (its `tools/shaders/shaderc_lib.py`). What changed: `docs/research/mkw-recomp-sm86.md` |
| nvsass-disassembler: the SASS encoding specification's reader and the table-driven decoder (through mkw-recomp `sm86/decode/` @ 6de36c19) | https://github.com/reoLantern/nvsass-disassembler | 28f9064 | MIT (Copyright (c) 2026 Mingyuan Ma), `sm86/decode/LICENSE.nvsass-disassembler` | `sm86/decode/spec.py`, `sm86/decode/decoder.py` (ported: fields by name, a path only, no command line). No specification is in the tree (decision 0010) |
| SavageWindRecomp: the flow structuring's idea and cases (`runtime/nvn/maxwell/translate.c` structure_flow, through mkw-recomp's `flow.py`) | https://github.com/Revivedx/SavageWindRecomp | 663cff16 | MIT | `sm86/front/flow.py` |
| Ryujinx 1.3.2 `Ryujinx.Graphics.Shader` (as vendored in nxnative): the SHFL rules (`HelperFunctionManager.cs` GenerateShuffle*) and FSWZADD's table (`SwizzleAdd.glsl`), as GLSL through mkw-recomp; the rest is facts (header fields, attribute addresses, special registers), no code | https://github.com/Ryujinx/Ryujinx | 1.3.2 | MIT (Copyright (c) Ryujinx Team and Contributors) | `sm86/glsl/common.py` (`SHFL_FN`), `sm86/glsl/thread.py` (`fswzadd`) |
| mkw-recomp: IABS written as x times its sign, against NVIDIA's compiler narrowing `abs()` of a small select (phase 5c) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `sm86/glsl/alu.py` (`iabs`, from its `sm86/translate/glsl/alu.py`) |
| ASTC LDR decoder (mkw-recomp `runtime/gfx/nvn/tex/tex_astc.c` @ 6de36c19, itself LAS Recomp `runtime/nvn/astc.c` @ da35b83a) | https://github.com/adriadam10/mkw-recomp; LAS Recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a; da35b83a | MIT (Copyright (c) 2026 Adrià; LAS Recomp part Copyright (c) 2026 Peiikai) | `runtime/gfx/vk/vk_astc.c`, `vk_astc.h` (copied; header comment and include changed) |
| mkw-recomp: the Vulkan back end's ideas (phase 5c: a pool's range committed before it is imported, from its `runtime/gfx/vk/vk_mem_back.c` import_host; the device-fault and diagnostics rows of the capability table), our code | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/nvn/nvn_pool.c` (commit before import), `runtime/gfx/vk/vk_caps.c`. What was taken: `docs/research/mkw-recomp-graphics.md` |
| Vulkan-Headers 1.4.368: the Vulkan C headers the back end compiles against (fetched by `tools/build/deps.py`, archive sha256 5c5c6f64fcce28a24cc934143a048707af036a858e4ed11d7f71fe016006ecda; the loader is the system's, opened at run time) | https://github.com/KhronosGroup/Vulkan-Headers | v1.4.368 | Apache-2.0 OR MIT (Copyright 2015-2026 The Khronos Group Inc.) | included, not copied: `runtime/gfx/vk/*.c` |
| Mesa NAK SM70+ encoder (`src/nouveau/compiler/nak/sm70_encode.rs`, sha256 cd45b5d3...; system value numbers from `nak_private.h`, sha256 6a465437...; NIR's `fmulz` / `ffmaz` definition in `src/compiler/nir/nir_opcodes.py`, sha256 3befc299..., for FMZ) and nouveau's GV100 emitter (`nv50_ir_emit_gv100.cpp`, sha256 9ba4be36...; its `emitBRA` depth-mode field for CALL / RET): facts only (bit positions, operand forms, enum values), written by hand into the own SM86 table, each row naming its source; no code copied | https://gitlab.freedesktop.org/mesa/mesa | fec8830e9c94b1d67f3d8469467d5529fb2978cd (mesa-26.3.1) | MIT (NAK: Copyright 2022 Collabora, Ltd.; GV100 emitter: Copyright 2020 Red Hat Inc.) | `sm86/table/*.toml`. What was taken: `docs/research/mesa-nak-sm86.md` |
| nxnative `docs/reference/shaders.md` (sha256 1069dfba...): facts only (the geometry exit stub: LEPC writes its own address, 0x357 / 0x957 do nothing per thread), no code | https://github.com/seedds/nxnative | d7a32c04b969f8fa9cf4a0dc7e12da7126025de5 | MIT (Copyright 2026 seedds) | rows marked `nxnative:` in `sm86/table/*.toml` |
| mkw-recomp: a gamepad stick's dead zone by its family (Microsoft's values for Xbox sticks, a stand-in keeping the default) and the sounds' volume by category as an idea, our code | https://github.com/adriadam10/mkw-recomp | d8d47c8e | MIT (Copyright (c) 2026 Adrià) | `runtime/input/pad_map.c` (from its `runtime/input/input.c`), `runtime/audio/sound_group.c` (idea of its `runtime/audio/audio_tags.c`) |
| mkw-recomp: the six-axis sensor fusion (phase 9: the orientation from gyro and accelerometer, Mahony's gravity pull at 0.5/s within 15 % of 1 G, the axes and units of nn::hid::SixAxisSensorState; itself adapted from MacNativeGames `games/totk/runtime/motion_fusion.c` @ b75be8cf, MIT) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià; MacNativeGames part Copyright (c) 2026 MacNativeGames contributors) | `runtime/input/motion.c`, `motion.h` (ported from its `runtime/input/motion_fusion.c`: the history ring and its lock removed, the hid lifo keeps the history; gyro in revolutions a second in, as the console's units) |
| mkw-recomp: asking the gamepads' thread for a sample at the game's read (sharing one under 0.5 ms old, no second wait while the thread is late) and logging a stalled gamepad call, as ideas, our code | https://github.com/adriadam10/mkw-recomp | f2789d61 | MIT (Copyright (c) 2026 Adrià) | `runtime/input/pad_gamepad.c`, `pad_sdl.c`, `npad.c` (from its `runtime/input/input.c`) |
| mkw-recomp: motion from a DSU (Cemuhook) server (the protocol's packets, the axes, a request a second for every slot) | https://github.com/adriadam10/mkw-recomp | d44ba714 | MIT (Copyright (c) 2026 Adrià) | `runtime/input/pad_dsu.c` (adapted from its `runtime/input/dsu.c`: our sockets, a thread only while on, the values checked) |
| mkw-recomp: plain rumble (plano-14 V1: a Switch 2 game's vibration values on two rumble motors: each band split by frequency between the heavy and the light motor, `light_share`, energy summed per motor, the stronger side driving each; amplitude to the power 0.6 times a strength of 130 %; a side stale after 250 ms, each send lasting 250 ms, renewed every 50 ms, a change at most every 10 ms) | https://github.com/adriadam10/mkw-recomp | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | `runtime/input/rumble.c`, `rumble.h` (ported from its `runtime/sdk/ov/ov_input.c` `light_share` and `rumble_update` and `runtime/input/input.c` `rumble_motor`: a state per controller instead of per player, the timing driven by hid's sampling rounds, its racing-wheel and trigger outputs left out) |
| mkw-recomp: Switch 2 controllers over Bluetooth LE (the protocol, and which WinRT and BlueZ interfaces carry it) | https://github.com/adriadam10/mkw-recomp | d44ba714 | MIT (Copyright (c) 2026 Adrià) | `runtime/input/switch2_proto.c`, `switch2_proto.h`, `runtime/platform/win32/plat_win32_ble.c`, `runtime/platform/linux/plat_linux_ble.c` (from its `runtime/input/switch2_proto.h`, `switch2_win.c` and `linux_switch2.c`: split into a protocol, a session of our own and a transport that knows no controller) |
| mkw-neo: the Switch 2 controllers' Bluetooth protocol, which mkw-recomp ported | https://github.com/seedds/mkw-neo | cfa62ddc | MIT (Copyright (c) seedds) | `runtime/input/switch2_proto.c`, `switch2_proto.h` |
| windows-rs: interface ids and method order of the WinRT Bluetooth interfaces (facts, through mkw-recomp) | https://github.com/microsoft/windows-rs | as mkw-recomp d44ba714 | MIT (Copyright (c) Microsoft Corporation) | `runtime/platform/win32/plat_win32_ble.c` |
| FlexInput: the report-rate descriptor of the Switch 2 controllers (through mkw-recomp) | https://github.com/x-iso/FlexInput | as mkw-recomp d44ba714 | MIT (Copyright (c) x-iso) | `runtime/input/switch2_proto.h` |
| SDL3 3.4.22: the gamepad layer and its HIDAPI drivers behind the computer's controllers (phase 9), fetched by `tools/build/deps.py` (the release's source, archive sha256 60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427). On Windows `SDL3.dll` is built with the three zlib-licensed SDL patches from RenHDrum v0.9.1 (commit 6a80e889, integrations/sdl3/sdl3-patches). The build exports the three HD rumble functions on Windows (plano-14 C2: the official MinGW release's CMake arguments without its test library, plus `SDL_HIDAPI_LIBUSB=ON` and `SDL_HIDAPI_LIBUSB_SHARED=ON`, vendor info `mtf-recomp-v2`, the project's clang) so that it has the Switch 2 controllers' driver; it is copied beside the executables and opened at run time. On Linux the distribution's `libSDL3.so.0` is opened | https://github.com/libsdl-org/SDL | release-3.4.22 | Zlib (Copyright (C) 1997-2026 Sam Lantinga) | included, not copied: `runtime/input/pad_sdl.c` includes its headers and calls its API through pointers looked up at run time; no SDL source is in the tree |
| libusb 1.0.29 (Windows): the USB library SDL3's Switch 2 driver talks to the controller through (plano-14 C2), fetched by `tools/build/deps.py`: the official Windows release (`libusb-1.0.29.7z`, sha256 964a38152ca9a104cd00ec8d2f0617b89cd814f9b635e29763c68563d951521d) and its source release (`libusb-1.0.29.tar.bz2`, sha256 5977fc950f8d1395ccea9bd48c06b3f808fd3c2c961b44b0c2e6e29fc3a70a85) | https://github.com/libusb/libusb | v1.0.29 | LGPL-2.1-or-later (Copyright (C) 2007-2009 Daniel Drake, 2001 Johannes Erdfelt, and the authors in its `AUTHORS`); shipped as the release's `MinGW64/dll/libusb-1.0.dll`, unmodified, with its `COPYING` (as `libusb-1.0.LICENSE.txt`) and the source release (`libusb-1.0.29.tar.bz2`) beside it in a build, in `licences/libusb` in a release (LGPL-2.1 section 4) | not in the tree and not compiled into the project's code: `SDL3.dll` opens `libusb-1.0.dll` by name at run time (`SDL_LIBUSB_DYNAMIC`) and runs without it; SDL3 is built against `libusb.h` (structures, constants; the two inline helpers it uses are SDL's own copies, `src/hidapi/SDL_hidapi_libusb.h`: LGPL-2.1 section 5) and its import library, which only names the DLL. What was read: `docs/research/controls-plano-14.md#sdl-3422-with-libusb-c2` |
| CMake 4.5.1 and Ninja 1.13.2: build tools of SDL3 (plano-14 C2), Python dependencies in `pyproject.toml` (dev group); nothing of them is shipped | https://cmake.org; https://ninja-build.org (PyPI packages `cmake`, `ninja`) | 4.5.1; 1.13.2 (`uv.lock`) | BSD-3-Clause (CMake; its PyPI packaging Apache-2.0); Apache-2.0 (Ninja) | used, not copied: `tools/build/deps.py` `build_sdl3` |
| RenHDrum 0.9.1: HD rumble on the controllers it has an engine for (phase 9), fetched by `tools/build/deps.py` (tag v0.9.1 = 6a80e889, archive sha256 9945eef80a6de4dfda27a780dd64c6a4ec93ad18e1f67cb0a047d3070896b93f; `renhdrum.dll` sha256 4961f1d3d03e64c74fbb0905c4b96c677b0744475defee9678a7007993885bfc, copied beside the Windows executables and opened at run time) | https://github.com/trzz1214/RenHDrum | v0.9.1 | MIT OR Apache-2.0 (Copyright (c) 2026 Three-Dola), with its `NOTICE` (attributions: Ryujinx and Ryubing, MIT; dekuNukem; switchbrew; and others); a binary release carries `LICENSE-MIT`, `LICENSE-APACHE`, `NOTICE` and the `COPYING` of Opus (BSD-3-Clause), whose CELT code is compiled into `renhdrum.dll`. The build uses the core library, its recomp C bridge and the separately zlib-licensed SDL3 patches listed above: its GPL-3.0 reference patches and emulator integrations come in the same archive and are not built, used or read | compiled with the project's two patches (the Bluetooth pulse, a sound for one controller): `integrations/recomp-c/bridge/renhdrum_recomp_bridge.c` (MIT OR Apache-2.0) built from `build/deps` into the Windows executables; `runtime/input/pad_sdl.c` calls its API and defines the host hooks it asks for |
| MarioTennisFeverRecomp (the owner's earlier project): indirect draws (`runtime/vk_exec_draw.c` `op_draw_idx_ind`, `op_draw_ind_multi`: the commands on the pool buffer, the record sizes, the default stride, the 4-byte alignment, quads and byte indices refused) | the owner's repository (private) | cf470a7a753d3ee1b8ea165717ed3923d40baa3d | MIT (Copyright (c) 2026 Kayo Chiaradia and the MTF Recomp contributors) | ported: `runtime/gfx/vk/vk_exec_indirect.c` (reorganised: a plan decided without a GPU, refusals by capability row, one command per record without multiDrawIndirect, our pool rules for the ranges) |
| MarioTennisFeverRecomp (the owner's earlier project): the clip-space correction of a viewport past the device's limits (commit 206495b: `runtime/vk_exec_draw.c` `record_fixed` and the translator's patch 0020: on an axis past the limits the host viewport is the target's extent, and the geometry program moves each vertex back to the game's window position) | the owner's repository (private) | 206495bccfebd79dba4c6402cddb3c9129f4b548 | MIT (Copyright (c) 2026 Kayo Chiaradia and the MTF Recomp contributors) | the idea, written again: `runtime/gfx/vk/vk_viewport.c` (the arithmetic the self-test runs without a GPU) and the translator's `viewport_fix` binding, carried only by passthrough programs that fan out by the viewport mask (nothing of the old translator's code) |
| MarioTennisFeverRecomp (the owner's earlier project): the icon and logo drawing (`tools/make_icon.py`: the tennis ball with its seam and fever trail, the gradients, the small sizes' own master, the .ico of PNG entries) | the owner's repository (private) | 1aa1c097efd1c597353679d18bbce9487973716a | MIT (Copyright (c) 2026 Kayo Chiaradia and the MTF Recomp contributors) | ported: `tools/brand/make_icon.py` (the drawing unchanged; new outputs: the Windows resource script, the menu's logo pixels as a C header, `--out`) |
| stb_truetype 1.26: the settings menu's glyphs (TrueType and CFF outlines rasterised into its atlas), fetched by `tools/build/deps.py` (`STB_TRUETYPE`, one header at the commit, sha256 ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab) | https://github.com/nothings/stb | f58f558c120e9b32c217290b80bad1a0729fbb2c | MIT or public domain (Unlicense), at the licensee's choice (Copyright (c) 2017 Sean Barrett): MIT taken | used, not copied: compiled once in `runtime/ui/ui_stb.c`; called from `runtime/ui/ui_font.c` |
| stb_image 2.30: the golden picture of the `ui-golden` self-test read back (PNG only), fetched by `tools/build/deps.py` (`STB_IMAGE`, sha256 594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3) | https://github.com/nothings/stb | f58f558c120e9b32c217290b80bad1a0729fbb2c | MIT or public domain (Unlicense), at the licensee's choice (Copyright (c) 2017 Sean Barrett): MIT taken | used, not copied: compiled in `runtime/ui/ui_stb.c`; called from `runtime/tests/test_ui.c` |
| Noto Sans 2.015, Regular and SemiCondensed (unhinted TrueType): the Latin, Greek and Cyrillic outlines of the built-in text font types (SemiCondensed in type 3) and the letters of the button icons (Regular, grown by an offset; decision 0011), fetched by `tools/build/deps.py` (`FONT_PINS`: Regular sha256 f3961a9c..., SemiCondensed sha256 502ac646...; the licence text `OFL.txt` from notofonts/latin-greek-cyrillic @ ffaec0a756877220dbf718ce08b8479a0be82479, sha256 cee9892f...) | https://github.com/notofonts/notofonts.github.io (`fonts/NotoSans/unhinted/ttf/`) | 28b15b4b43b7bed62b5cf6e6b0b5ff5846270535 | SIL Open Font License 1.1 (Copyright 2022 The Noto Project Authors); no Reserved Font Name. The built fonts are Modified Versions under the OFL with names of their own (MTFR Sans, MTFR Sans SC, SC Ext, TC, KR, MTFR Buttons) and ship with `OFL-Noto-Sans.txt` and `OFL-MTFR-Buttons.txt` | built, not in the tree: `tools/fonts/text_fonts.py` and `button_font.py` make the letters of every `build/fonts/` text font and `buttons.ttf`; the icons' own shapes are drawn by the project (`tools/fonts/buttons.toml`) |
| Noto Sans Math 3.000, Noto Sans Symbols 2.003 and Noto Sans Symbols 2 2.008 (Regular, unhinted TrueType): the symbols of the built-in text fonts' coverage additions that no Noto Sans or Noto Sans CJK font has (decision 0011, `tools/fonts/coverage.toml`), fetched by `tools/build/deps.py` (`FONT_PINS`: Math sha256 b127e846..., Symbols 6eea9cb4..., Symbols 2 c4a0a80f...) | https://github.com/notofonts/notofonts.github.io (`fonts/NotoSansMath/`, `NotoSansSymbols/`, `NotoSansSymbols2/` `unhinted/ttf/`) | 28b15b4b43b7bed62b5cf6e6b0b5ff5846270535 | SIL Open Font License 1.1 (Math: Copyright 2022 Google LLC; Symbols and Symbols 2: Copyright 2022 The Noto Project Authors); no Reserved Font Name. The built fonts that draw from them ship with `OFL-Noto-Sans-Symbols.txt` (the OFL text under the three notices) | built, not in the tree: `tools/fonts/text_fonts.py` draws the additions into `build/fonts/` types 0 to 4 |
| Noto Sans CJK 2.004, the regional subset OpenType fonts JP, SC, TC and KR (Regular): Japanese in type 0, Chinese simplified, Chinese traditional and Korean in types 1, 3 and 4 (decision 0011), fetched by `tools/build/deps.py` (`FONT_PINS`: JP sha256 dff723ba..., SC faa6c9df..., TC 5bab0cb3..., KR 69975a0a...; its `LICENSE`, sha256 6a73f954...) | https://github.com/notofonts/noto-cjk (`Sans/SubsetOTF/`) | f8d157532fbfaeda587e826d4cd5b21a49186f7c | SIL Open Font License 1.1 (© 2014-2021 Adobe); no Reserved Font Name. The built fonts are Modified Versions with names of their own (MTFR Sans, MTFR Sans SC, TC, KR) and ship with `OFL-Noto-Sans-CJK.txt` | built, not in the tree: `tools/fonts/text_fonts.py` makes `build/fonts/standard.ttf`, `chinese-simplified.otf`, `chinese-traditional.otf`, `korean.otf` |
| Atkinson Hyperlegible Next 2.001, Regular and Bold (TrueType): the settings menu's texts in the languages with Latin letters, fetched by `tools/build/deps.py` (`FONT_PINS`: Regular sha256 88ed5c31..., Bold 99441404...; its `OFL.txt`, sha256 aca6a428...) | https://github.com/googlefonts/atkinson-hyperlegible-next (`fonts/ttf/`) | 7925f50f649b3813257faf2f4c0b381011f434f1 | SIL Open Font License 1.1 (Copyright 2020-2024 The Atkinson Hyperlegible Next Project Authors); no Reserved Font Name. Shipped unchanged as `menu-regular.ttf` and `menu-bold.ttf` with `OFL-Atkinson-Hyperlegible-Next.txt` | not in the tree: `tools/fonts/build_fonts.py` copies them into `build/fonts/` |
| Encode Sans, the variable font (weight and width axes): the program's name in the settings menu's banner, fetched by `tools/build/deps.py` (`FONT_PINS`: sha256 7735320a...; its `OFL.txt`, sha256 b47f4d63...) | https://github.com/google/fonts (`ofl/encodesans/`) | 3908f69bac3b1e31786bf9c9af2f7935ca48cd74 | SIL Open Font License 1.1 (Copyright 2020 The Encode Project Authors), Reserved Font Name "Encode Sans". The built font is a Modified Version with a name of its own (MTFR Display) and ships with `OFL-Encode-Sans.txt` | built, not in the tree: `tools/fonts/build_fonts.py` (`menu_display`) makes `build/fonts/menu-display.ttf` |
| fontTools 4.69 and skia-pathops 0.9: build tools of the font set (subsetting, merging, the cubic-to-quadratic conversion and the path booleans of the icons), Python dependencies in `pyproject.toml`; nothing of them is shipped | https://github.com/fonttools/fonttools; https://github.com/fonttools/skia-pathops | 4.69.1; 0.9.2 (`uv.lock`) | MIT (fontTools); BSD-3-Clause (skia-pathops, with Skia's BSD-3-Clause) | used, not copied: `tools/fonts/*.py` |
| totk-pc-recomp: the sampling profiler (`runtime/prof_win.c`: a thread that stops each other thread in turn, copies its stack and unwinds the copy with `RtlVirtualUnwind` after `ResumeThread`, nothing allocated or locked while a thread is stopped; a thread that ran no cycle since its previous sample repeats its previous chain; slow-frame windows; `tools/prof_report.py`) | totk-pc-recomp | 3e8137f | MIT (Copyright (c) 2026 Valiantsin Dzerakh), `recomp/LICENSE.totk-pc-recomp` | `runtime/platform/win32/plat_win32_sample.c` (written after it: the unwind of the copy with the registers moved into it, the zero slack, the idle test; only the system's part kept there), `runtime/core/base/prof.c` (the slow-frame idea; the chain trie, the binary file, frame windows and the waiting runs are new), `tools/perf/prof_report.py` (new; the summary of a slow frame per thread after it). What changed: `docs/research/sampling-profilers.md` |
| mkw-recomp: the same profiler, grown (`runtime/core/diag/prof_win.c`: thread roles, `MKW_PROFILE_CPU`, the frame range, the idle rule also outside slow frames; `tools/analisis/windows/prof_win.py`) | https://github.com/adriadam10/mkw-recomp | 97364a250b653bbfb0e747d75cedef3d0c3b2346 | MIT (Copyright (c) 2026 Adrià) | the same files as the totk-pc-recomp profiler row |
| Rust crates of the launcher (`launcher/Cargo.lock`, fetched once from crates.io, built offline): `serde_json` 1.0.157 (the strings files), with `itoa` 1.0.19, `memchr` 2.8.4, `serde_core` 1.0.230, `zmij` 1.0.23; `windows-sys` 0.60.2 (the Win32 calls), with `windows-targets` 0.53.5, `windows_x86_64_gnu` 0.53.1 (and `windows-link` 0.2.1, `serde`, `serde_derive`, `syn`, `quote`, `proc-macro2`, `unicode-ident` in the lock file, not compiled into the program) | https://crates.io | the versions named (`launcher/Cargo.lock`) | MIT OR Apache-2.0 (`serde_json`, `serde_core`, `itoa`, `windows-sys`, `windows-targets`, `windows_x86_64_gnu`); Unlicense OR MIT (`memchr`); MIT (`zmij`); MIT taken | linked, not copied: `launcher/core/src/texts.rs` (`serde_json`), `launcher/app/src/windows/` (`windows-sys`); the Rust standard library (MIT OR Apache-2.0) |
| mk8-pc-recomp (the owner's Mario Kart 8 Deluxe recompilation, a private repository): the performance monitor's behaviour only (the five modes and their order, F10 stepping through them, the four corners, the short line under the settings menu, the half-second rate, a 1% low, a 4 s graph, the GPU's time per frame, pipelines over 4 s, the machine sampled twice a second in full). Its monitor is GPL-3 code derived from Longshot's FPS counter (GPL-3.0-or-later, its notices): ideas only, no code, text or value taken, nothing translated | mk8-pc-recomp; Longshot | 823045aeba9d33bbe545b3479e14b284b14b87bc; Longshot 4d1e555f (as named there) | GPL-3.0 (both): read for behaviour only | written new: `runtime/ui/ui_perf*.c/.h`, `runtime/core/base/perf_frames.c/.h`, `runtime/gfx/backend/gfx_perf.c/.h`. What was read and decided: `docs/research/perf-monitor-mk8dx.md`. Since 2026-12-09 the layout (the levels, places, sizes, colours, formats and rules) is Longshot's FPS counter's, read in Longshot itself (`game/mods/fps-counter`, `gpu/vk/fps_stats.h`, `vk_stats.cpp` at 802ab11) as a specification: facts only, no code, no function body, no data table taken: `docs/research/perf-monitor-longshot.md` |
| totk-pc-recomp and mkw-recomp: the pipeline cache saved during the run (plano-8 batch A: builds holding a lock shared and only the copy of the cache's data exclusive, on every driver; the save that tries for the lock in 2 ms steps for about 2 s and is put off otherwise; a below-normal saver thread after a quiet time; mkw-recomp's size compare before a write) | totk-pc-recomp; https://github.com/adriadam10/mkw-recomp | 1657c6b; 67e85335 | MIT (Copyright (c) 2026 Valiantsin Dzerakh; Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_pipe.c` `cache_save`, `saver_main` (adapted, written anew: a 5 s quiet time, the atomic file replace; `docs/research/pipelines-ahead.md`) |
| mkw-recomp: when the pipeline cache is saved (the creation feedback's misses counted, and the content's hash compared with the file's when the size did not change), our code | https://github.com/adriadam10/mkw-recomp | 1b0d12af | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_pipe.c` (from its `runtime/gfx/vk/pipe/vk_pipe_cache.c`) |
| mkw-recomp: the pipeline key list (plano-8 batch A: a record of the pipeline's state with its shaders named by key instead of the run's pointers, deduplicated by a hash set of the records, a cut file keeping its whole records and written again, the list written by the cache saver or at the end of the run) | https://github.com/adriadam10/mkw-recomp | 67e85335 | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_pipe_keys.c` (adapted, written anew: a hash per record checked when read, every field's range checked, a bound, the file written whole and atomically; `docs/research/pipelines-ahead.md`) |
| mkw-recomp and totk-pc-recomp: the ideas of pipelines made ahead from the key list (plano-8 batch A: at the start, on below-normal background threads, each entered as being made under the key a draw computes so the draw finds it), our code | https://github.com/adriadam10/mkw-recomp; totk-pc-recomp | 67e85335; 1657c6b | MIT (Copyright (c) 2026 Adrià; Copyright (c) 2026 Valiantsin Dzerakh) | `runtime/gfx/vk/vk_pipe_prewarm.c`, `vk_pipe.c` the made table (written anew; differences in `docs/research/pipelines-ahead.md#made-ahead`) |
| mkw-recomp: the shader pack and the preload at the start (plano-15 and plano-21 batch S1: one file `shaders.pack` of the translations with an index sorted by key, its entries found by binary search, valid only while the folder holds no loose file of another size (mkw-recomp: only while the folder was not written after it); every translation loaded at the start on a thread of its own; its `gfx_shader_pack_open`/`_read`/`_keys`, `tools/shaders/pack.py` and `gfx_shader_preload_start`). Adapted and reorganised, not copied: the format, the binary interface record that replaces the JSON, the whole-file read, the size check and the threads are this project's | https://github.com/adriadam10/mkw-recomp | 8bd338a45dbf8df1645397f0fa403c5ed8fa1c6e | MIT (Copyright (c) 2026 Adrià) | `tools/shaders/pack.py`, `runtime/gfx/vk/vk_shader_pack.c`, `runtime/gfx/vk/vk_shader_preload.c`. What was read and what changed: `docs/research/shader-pack.md` |
| mkw-recomp: frame generation by optical flow (the luma pyramid, the three-level block search with its constants, the median, the synthesis per pixel among candidates, all pictures of a game frame drawn in one submission) | https://github.com/adriadam10/mkw-recomp | d8d47c8e | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/framegen/*.comp`, `runtime/gfx/vk/vk_framegen.c` (from its `runtime/shaders/framegen/`, `runtime/gfx/vk/device/vk_framegen.c`); the cut, the factor's hold and the clock are ours |
| mkw-recomp: automatic frame generation that gives way when it slows the game (the tests, trials and waits of its `fg_fit.c`) | https://github.com/adriadam10/mkw-recomp | c433785b | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_fg_fit.c`, `vk_fg_fit.h` (its rule and constants); the frame times fed to it and the test are ours |
| mkw-recomp: the recorder thread (the ring, the packets with their arrays inside, the drain before a buffer ends, the store fence before the tail; its design follows LAS Recomp's `runtime/nvn/vulkan/record.c`, MIT, Copyright (c) 2026 Peiikai) | https://github.com/adriadam10/mkw-recomp | c6628612 | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_record.c` (from its `runtime/gfx/vk/device/vk_rec.c`, `vk_rec_cmds.c`); the entry points replaced in the loader's table and the publishing in groups are ours |
| totk-pc-recomp and mkw-recomp: the recorder's timed poll and its larger publish group on few processors; SleepThread on the thread's own high-resolution timer; the 1 µs timer slack on Linux | totk-pc-recomp; https://github.com/adriadam10/mkw-recomp | 386de519; f2789d61 | MIT (Copyright (c) 2026 Valiantsin Dzerakh; Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_record.c` (from its `runtime/vk_rec.c`), `runtime/core/kernel/kern_thread.c` (after its `runtime/kernel.c`, our code), `runtime/platform/linux/plat_linux.c` (after mkw-recomp's `runtime/platform/linux_sync.c`) |
| totk-pc-recomp: finished recordings held by count, the recording buffer handed over at EndRecording (from 32 KiB, at least half full, at most 4 MiB), the buffers kept for reuse and the check against changed bytes (its TOTK_MAINCOPY and TOTK_ENDHAND; the calls by reference are not taken) | totk-pc-recomp | 8b06f0cc; 6d4ccf92 | MIT (Copyright (c) 2026 Valiantsin Dzerakh) | `runtime/gfx/nvn/nvn_stream.c`, `.h`, `nvn_cmdbuf.c` (after its `runtime/nvn_api_cmd.c`, our code) |
| totk-pc-recomp: refused memory asked for again while the page file grows (its `runtime/oom.c`: the 10 ms retry, the 30 s bound, the commit figures logged) | totk-pc-recomp | 386de519 | MIT (Copyright (c) 2026 Valiantsin Dzerakh) | `runtime/core/base/mem_wait.c`, `.h` |
| SavageWindRecomp: the program's code read ahead in 4 MiB pieces (its `runtime/gamelib.c`), a drive's seek penalty and the pack read in file order on a hard disk (its `runtime/nvn/vulkan/cache_pack.c`) | https://github.com/Revivedx/SavageWindRecomp | a1dbf05 | MIT (Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors; Copyright (c) 2026 Peiikai, LAS Recomp) | `runtime/core/boot/code_ahead.c`, `runtime/platform/win32/plat_win32_file.c` (`plat_path_seeks`), `runtime/gfx/vk/vk_shader_pack.c` (`vk_pack_read_ahead`, our code) |
| mkw-recomp: memory priorities (its `runtime/gfx/vk/mem/vk_mem_prio.c`: 0.9 for the blocks of render targets, 0.5 for the rest, changed later with pageable memory) | https://github.com/adriadam10/mkw-recomp | f2789d61 | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_mem.c` |
| mkw-recomp: the load line of the log (the grouping of threads by name, the core clock by multiplications, the wording) | https://github.com/adriadam10/mkw-recomp | ba8ca50a | MIT (Copyright (c) 2026 Adrià) | `runtime/core/base/cpu_load.c` (from its `runtime/core/diag/cpuload.c`); the thread list, the system figures and the test are ours |
| mkw-recomp: importing a save made elsewhere (the search below the picked folder, the newest of several, the copy first, the refusals; its `tools/prepare/saves.py`) | https://github.com/adriadam10/mkw-recomp | 2e0e9939 | MIT (Copyright (c) 2026 Adrià) | Idea, our code: `launcher/core/src/save_import.rs` |
| mkw-recomp: the command-memory callback called only when a command buffer has no command memory (its `runtime/gfx/nvn/api/nvn_api_cmd.c`) | https://github.com/adriadam10/mkw-recomp | f2789d61 | MIT (Copyright (c) 2026 Adrià) | Idea, our code: `runtime/gfx/nvn/nvn_cmdbuf.c` (`nvn_cmdbuf_account`) |
| mkw-recomp: a display that keeps the window's images (its `gfx_acquire.c` and the cases of its test) | https://github.com/adriadam10/mkw-recomp | 417543e1 | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_wsi_rule.c`, `present-acquire` in `runtime/tests/test_present.c` |
| mkw-recomp: a submission refused for memory made again (its `vk_submit_retry.c`) | https://github.com/adriadam10/mkw-recomp | c4e7219f | MIT (Copyright (c) 2026 Adrià) | `runtime/gfx/vk/vk_submit.c` |
| mkw-recomp: a stack that cannot grow waits for memory (its `win32_stack.c` and the test's harness) | https://github.com/adriadam10/mkw-recomp | 5b210b4e | MIT (Copyright (c) 2026 Adrià) | `runtime/platform/win32/plat_win32_stack.c`, `tests/stack_harness.c`, `tests/test_win32_stack.py` |
| mkw-recomp: made pictures' images asked for again, SDL's audio asked for once, `VK_ERROR_UNKNOWN` as a lost GPU | https://github.com/adriadam10/mkw-recomp | 4a874bac, 46427e38, c5c2fce4 | MIT (Copyright (c) 2026 Adrià) | Ideas, our code: `vk_framegen.c`, `pad_sdl.c`, `vk_ctx.c` |
| SavageWindRecomp: the profile-guided build of the runtime alone (its `Makefile` `PGO=gen` / `PGO=use` and `tools/pgo/README.md`: the flags, atomic counters without value profiling, a profile per process, replacing instead of merging with the old one, no branch under the training macro) | https://github.com/Revivedx/SavageWindRecomp | a1dbf05 | MIT (Copyright (c) 2026 Revivedx and the Savage Wind Recomp contributors; Copyright (c) 2026 Peiikai, LAS Recomp) | Idea and flags, our code: `tools/build/pgo.py`, `runtime/platform/plat_profile.h` |
| SkyboundTotk: the optical flow and synthesis mkw-recomp's follow (`a64-kit/gpu/render/rx_framegen.cpp`, through mkw-recomp) | https://github.com/NotRexed/SkyboundTotk | a4495f95b5e5ab6562d603058dcaa3457d0c8027 | MIT (Copyright (c) 2026 NotRexed) | the same files as the row above |
| Longshot: the idea of pipeline state lists kept in the repository, merged from runs and made ahead by every installation from its first start, and of runs that do not list what the shipped list holds (ideas only: its `assets/pipeline_states/README.md` and its scripts' descriptions read; no code, no record layout, no list taken) | Longshot (a static recompilation of another game) | 8fd3b3b | GPL-3.0: read for ideas only | written new: `runtime/gfx/vk/vk_pipe_states.c`, `tools/gfx/pipe_states.py`, the union in `runtime/gfx/vk/vk_pipe_prewarm.c`, the hold-back in `runtime/gfx/vk/vk_pipe_keys.c`. What was read and decided: `docs/research/pipeline-states-longshot.md`, decision 0015 |

Later phases that port mkw-recomp modules (graphics, audio, the SM86 translator) add one row per module, with its commit and the
files that carry it, in the same change.

AMD FSR SDK v2.4.0, commit `7539ae8b6568ad29ed78a753404351daf3b5cca7`. The Vulkan C ABI in `runtime/gfx/vk/vk_ffx.h` describes a subset of AMD's MIT-licensed public headers. The optional binaries carry AMD's separate FSR SDK licence and are obtained by the installer. [Source and licence](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/docs/license.md)
NVIDIA DLSS is an optional download from NVIDIA's DLSS repository. The installer keeps the corresponding NVIDIA
RTX SDKs licence text beside the model. Windows and Linux pins and hashes are listed in
[the manifest](assets/vendor-runtimes.json). [Windows licence](https://github.com/NVIDIA/DLSS/blob/9981c6350dc58c0ce21f024fd65e31e851c31689/LICENSE.txt)
and [Linux licence](https://github.com/NVIDIA/DLSS/blob/374959484e79a640feaba44c93ac8cfb0a03f5b5/LICENSE.txt).

Intel XeSS-SR is an optional Windows x86-64 download from [Intel XeSS SDK v3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2).
The installer fetches the library and [Intel Simplified Software License](https://github.com/intel/xess/blob/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/LICENSE.txt)
from the revision pinned in [the manifest](assets/vendor-runtimes.json). The local Vulkan adapter uses the public
C interface. No Intel library or SDK headers are bundled with the source.

Setup uses serde and serde_derive 1.0.230, proc-macro2 1.0.107, quote 1.0.47 and syn 3.0.10 (MIT OR Apache-2.0), and unicode-ident 1.0.27 ((MIT OR Apache-2.0) AND Unicode-3.0), from crates.io. Cargo.lock pins their checksums.

## Tools a release carries

The preparation runs on the player's PC with these, unmodified and trimmed to what it starts
(`tools/release/make_release.py`). None of their code is in the tree.

| Component | Version | Licence |
|---|---|---|
| [llvm-mingw](https://github.com/mstorsjo/llvm-mingw): clang, lld, compiler-rt, libunwind, libc++ | 20261104 (LLVM 23.1.5) | Apache-2.0 WITH LLVM-exception (`tools/llvm/LICENSE.TXT`) |
| [mingw-w64](https://www.mingw-w64.org) headers, runtime and winpthreads: in `tools/llvm`, and its start-up code in every program and library built here | with llvm-mingw | ZPL-2.1, MIT and BSD-like, per file (`licences/mingw-w64`) |
| [CPython](https://www.python.org), as [python-build-standalone](https://github.com/astral-sh/python-build-standalone) builds it, with OpenSSL, SQLite, libffi, zlib, bzip2, liblzma, Zstandard, mpdecimal and Expat | 3.14.7 | PSF-2.0; each library its own (`tools/python/LICENSE.txt`, `licences/python`) |
| [NumPy](https://numpy.org), with OpenBLAS and the others it names | 2.5.5 | BSD-3-Clause and those of its `dist-info/licenses` |
| [shaderc](https://github.com/google/shaderc) with [glslang](https://github.com/KhronosGroup/glslang), and [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools), from the Vulkan SDK | SDK 1.4.363.0 | Apache-2.0; glslang BSD-3-Clause, BSD-2-Clause, MIT and Apache-2.0, per file (`licences/shaderc`, `glslang`, `spirv-tools`, `spirv-headers`) |
| [Rust](https://www.rust-lang.org)'s standard library, inside the launcher and the setup program, with the GCC runtime parts of its Windows target | 1.97.1 | MIT OR Apache-2.0; GCC's under the Runtime Library Exception (`licences/rust`) |

## Desktop setup and launcher dependencies

The following crates.io releases comprise the workspace lockfile across targets. Their manifests
give the licence expressions below. For alternative licences the project uses the permissive
option. Four licences outside the MIT, Apache-2.0 and zlib set appear, all permissive and attribution-only: BSL-1.0
(clipboard-win, error-code: the Windows clipboard path of arboard), ISC (libloading), Unicode-3.0 (yoke, zerofrom and
their derive crates) and BSD-2/3-Clause (always as one alternative of a dual licence with Apache-2.0 or MIT). They
are accepted by the project's rule (`AGENTS.md`, dependencies, 2026-12-12). Keep the notices supplied in the crates with binary distributions. The setup window
loads the package's MTFR fonts covered above.

| Crate | Version | Licence |
|---|---|---|
| accesskit | 0.25.2 | MIT OR Apache-2.0 |
| accesskit_atspi_common | 0.21.2 | MIT OR Apache-2.0 |
| accesskit_consumer | 0.39.3 | MIT OR Apache-2.0 |
| accesskit_ios | 0.3.0 | MIT OR Apache-2.0 |
| accesskit_macos | 0.27.3 | MIT OR Apache-2.0 |
| accesskit_unix | 0.24.2 | MIT OR Apache-2.0 |
| accesskit_windows | 0.35.3 | MIT OR Apache-2.0 |
| accesskit_winit | 0.34.3 | Apache-2.0 |
| adler2 | 2.0.1 | 0BSD OR MIT OR Apache-2.0 |
| ahash | 0.8.17 | MIT OR Apache-2.0 |
| android-activity | 0.6.1 | MIT OR Apache-2.0 |
| android-properties | 0.2.2 | MIT |
| arboard | 3.7.0 | MIT OR Apache-2.0 |
| arrayvec | 0.7.9 | MIT OR Apache-2.0 |
| as-raw-xcb-connection | 1.0.1 | MIT OR Apache-2.0 |
| async-broadcast | 0.7.2 | MIT OR Apache-2.0 |
| async-channel | 2.5.0 | Apache-2.0 OR MIT |
| async-executor | 1.14.1 | Apache-2.0 OR MIT |
| async-io | 2.6.0 | Apache-2.0 OR MIT |
| async-lock | 3.5.0 | Apache-2.0 OR MIT |
| async-process | 2.6.0 | Apache-2.0 OR MIT |
| async-recursion | 1.2.0 | MIT OR Apache-2.0 |
| async-signal | 0.2.15 | Apache-2.0 OR MIT |
| async-task | 4.8.0 | Apache-2.0 OR MIT |
| async-trait | 0.1.92 | MIT OR Apache-2.0 |
| atomic-waker | 1.1.2 | Apache-2.0 OR MIT |
| atspi | 0.29.0 | Apache-2.0 OR MIT |
| atspi-common | 0.13.0 | Apache-2.0 OR MIT |
| atspi-proxies | 0.13.0 | Apache-2.0 OR MIT |
| autocfg | 1.5.1 | Apache-2.0 OR MIT |
| bitflags | 1.3.2 | MIT/Apache-2.0 |
| bitflags | 2.13.2 | MIT OR Apache-2.0 |
| block2 | 0.5.1 | MIT |
| block2 | 0.6.2 | MIT |
| blocking | 1.7.0 | Apache-2.0 OR MIT |
| bumpalo | 3.20.4 | MIT OR Apache-2.0 |
| bytemuck | 1.25.2 | Zlib OR Apache-2.0 OR MIT |
| bytemuck_derive | 1.12.1 | Zlib OR Apache-2.0 OR MIT |
| byteorder-lite | 0.1.0 | Unlicense OR MIT |
| bytes | 1.12.2 | MIT |
| calloop | 0.13.0 | MIT |
| calloop-wayland-source | 0.3.0 | MIT |
| cc | 1.14.0 | MIT OR Apache-2.0 |
| cfg-if | 1.0.5 | MIT OR Apache-2.0 |
| cfg_aliases | 0.2.2 | MIT |
| clipboard-win | 5.5.0 | BSL-1.0 |
| color | 0.3.3 | Apache-2.0 OR MIT |
| combine | 4.6.10 | MIT |
| concurrent-queue | 2.5.0 | Apache-2.0 OR MIT |
| core-foundation | 0.9.4 | MIT OR Apache-2.0 |
| core-foundation-sys | 0.8.7 | MIT OR Apache-2.0 |
| core-graphics | 0.23.2 | MIT OR Apache-2.0 |
| core-graphics-types | 0.1.3 | MIT OR Apache-2.0 |
| crc32fast | 1.5.6 | MIT OR Apache-2.0 |
| crossbeam-utils | 0.8.23 | MIT OR Apache-2.0 |
| crunchy | 0.2.4 | MIT |
| ctor | 0.10.1 | Apache-2.0 OR MIT |
| cursor-icon | 1.2.0 | MIT OR Apache-2.0 OR Zlib |
| dispatch | 0.2.0 | MIT |
| dispatch2 | 0.3.1 | Zlib OR Apache-2.0 OR MIT |
| dlib | 0.5.3 | MIT |
| downcast-rs | 1.2.1 | MIT/Apache-2.0 |
| dpi | 0.1.2 | Apache-2.0 AND MIT |
| dtor | 0.8.1 | Apache-2.0 OR MIT |
| ecolor | 0.38.0 | MIT OR Apache-2.0 |
| egui | 0.38.0 | MIT OR Apache-2.0 |
| egui-winit | 0.38.0 | MIT OR Apache-2.0 |
| either | 1.19.0 | MIT OR Apache-2.0 |
| emath | 0.38.0 | MIT OR Apache-2.0 |
| endi | 1.1.1 | MIT |
| enumflags2 | 0.7.12 | MIT OR Apache-2.0 |
| enumflags2_derive | 0.7.12 | MIT OR Apache-2.0 |
| epaint | 0.38.0 | MIT OR Apache-2.0 |
| equivalent | 1.0.3 | Apache-2.0 OR MIT |
| errno | 0.3.15 | MIT OR Apache-2.0 |
| error-code | 3.4.0 | BSL-1.0 |
| euclid | 0.22.14 | MIT OR Apache-2.0 |
| event-listener | 5.4.2 | Apache-2.0 OR MIT |
| event-listener-strategy | 0.5.4 | Apache-2.0 OR MIT |
| fastrand | 2.5.0 | Apache-2.0 OR MIT |
| fax | 0.2.7 | MIT |
| fdeflate | 0.3.7 | MIT OR Apache-2.0 |
| fearless_simd | 1.3.0 | Apache-2.0 OR MIT |
| fearless_simd_macros | 0.1.0 | Apache-2.0 OR MIT |
| find-msvc-tools | 0.1.18 | MIT OR Apache-2.0 |
| fixedbitset | 0.5.9 | MIT OR Apache-2.0 |
| flate2 | 1.1.11 | MIT OR Apache-2.0 |
| foldhash | 0.1.5 | Zlib |
| foldhash | 0.2.0 | Zlib |
| font-types | 0.12.7 | MIT OR Apache-2.0 |
| foreign-types | 0.5.0 | MIT/Apache-2.0 |
| foreign-types-macros | 0.2.4 | MIT/Apache-2.0 |
| foreign-types-shared | 0.3.1 | MIT/Apache-2.0 |
| futures-core | 0.3.34 | MIT OR Apache-2.0 |
| futures-io | 0.3.34 | MIT OR Apache-2.0 |
| futures-lite | 2.7.0 | Apache-2.0 OR MIT |
| futures-macro | 0.3.34 | MIT OR Apache-2.0 |
| futures-task | 0.3.34 | MIT OR Apache-2.0 |
| futures-util | 0.3.34 | MIT OR Apache-2.0 |
| gethostname | 1.1.0 | Apache-2.0 |
| getrandom | 0.4.4 | MIT OR Apache-2.0 |
| glifo | 0.5.0 | Apache-2.0 OR MIT |
| guillotiere | 0.7.0 | MIT/Apache-2.0 |
| half | 2.7.1 | MIT OR Apache-2.0 |
| harfrust | 0.15.0 | MIT |
| hashbrown | 0.15.5 | MIT OR Apache-2.0 |
| hashbrown | 0.17.2 | MIT OR Apache-2.0 |
| hermit-abi | 0.5.3 | MIT OR Apache-2.0 |
| hex | 0.4.3 | MIT OR Apache-2.0 |
| image | 0.25.10 | MIT OR Apache-2.0 |
| indexmap | 2.15.0 | Apache-2.0 OR MIT |
| itertools | 0.15.0 | MIT OR Apache-2.0 |
| itoa | 1.0.19 | MIT OR Apache-2.0 |
| jni | 0.22.4 | MIT OR Apache-2.0 |
| jni-macros | 0.22.4 | MIT OR Apache-2.0 |
| jni-sys | 0.3.1 | MIT OR Apache-2.0 |
| jni-sys | 0.4.1 | MIT OR Apache-2.0 |
| jni-sys-macros | 0.4.1 | MIT OR Apache-2.0 |
| jobserver | 0.1.35 | MIT OR Apache-2.0 |
| js-sys | 0.3.107 | MIT OR Apache-2.0 |
| kurbo | 0.13.1 | Apache-2.0 OR MIT |
| libc | 0.2.191 | MIT OR Apache-2.0 |
| libloading | 0.8.9 | ISC |
| libredox | 0.1.25 | MIT |
| linebender_resource_handle | 0.1.1 | Apache-2.0 OR MIT |
| linux-raw-sys | 0.12.1 | Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT |
| linux-raw-sys | 0.4.15 | Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT |
| lock_api | 0.4.14 | MIT OR Apache-2.0 |
| log | 0.4.35 | MIT OR Apache-2.0 |
| memchr | 2.8.4 | Unlicense OR MIT |
| memmap2 | 0.9.12 | MIT OR Apache-2.0 |
| memoffset | 0.9.1 | MIT |
| miniz_oxide | 0.8.9 | MIT OR Zlib OR Apache-2.0 |
| miniz_oxide | 0.9.1 | MIT OR Zlib OR Apache-2.0 |
| moxcms | 0.8.2 | BSD-3-Clause OR Apache-2.0 |
| ndk | 0.9.0 | MIT OR Apache-2.0 |
| ndk-context | 0.1.1 | MIT OR Apache-2.0 |
| ndk-sys | 0.6.0+11769913 | MIT OR Apache-2.0 |
| nohash-hasher | 0.2.0 | Apache-2.0 OR MIT |
| nom | 8.0.0 | MIT |
| num-traits | 0.2.19 | MIT OR Apache-2.0 |
| num_enum | 0.7.6 | BSD-3-Clause OR MIT OR Apache-2.0 |
| num_enum_derive | 0.7.6 | BSD-3-Clause OR MIT OR Apache-2.0 |
| objc-sys | 0.3.5 | MIT |
| objc2 | 0.5.3 | MIT |
| objc2 | 0.6.5 | MIT |
| objc2-app-kit | 0.2.2 | MIT |
| objc2-app-kit | 0.3.2 | Zlib OR Apache-2.0 OR MIT |
| objc2-cloud-kit | 0.2.2 | MIT |
| objc2-contacts | 0.2.2 | MIT |
| objc2-core-data | 0.2.2 | MIT |
| objc2-core-foundation | 0.3.2 | Zlib OR Apache-2.0 OR MIT |
| objc2-core-graphics | 0.3.2 | Zlib OR Apache-2.0 OR MIT |
| objc2-core-image | 0.2.2 | MIT |
| objc2-core-location | 0.2.2 | MIT |
| objc2-encode | 4.1.0 | MIT |
| objc2-foundation | 0.2.2 | MIT |
| objc2-foundation | 0.3.2 | MIT |
| objc2-io-surface | 0.3.2 | Zlib OR Apache-2.0 OR MIT |
| objc2-link-presentation | 0.2.2 | MIT |
| objc2-metal | 0.2.2 | MIT |
| objc2-quartz-core | 0.2.2 | MIT |
| objc2-quartz-core | 0.3.2 | Zlib OR Apache-2.0 OR MIT |
| objc2-symbols | 0.2.2 | MIT |
| objc2-ui-kit | 0.2.2 | MIT |
| objc2-ui-kit | 0.3.2 | Zlib OR Apache-2.0 OR MIT |
| objc2-uniform-type-identifiers | 0.2.2 | MIT |
| objc2-uniform-type-identifiers | 0.3.2 | Zlib OR Apache-2.0 OR MIT |
| objc2-user-notifications | 0.2.2 | MIT |
| once_cell | 1.21.4 | MIT OR Apache-2.0 |
| orbclient | 0.3.55 | MIT |
| ordered-stream | 0.2.0 | MIT OR Apache-2.0 |
| os_pipe | 1.2.4 | MIT |
| parking | 2.2.1 | Apache-2.0 OR MIT |
| parking_lot | 0.12.5 | MIT OR Apache-2.0 |
| parking_lot_core | 0.9.12 | MIT OR Apache-2.0 |
| peniko | 0.6.1 | Apache-2.0 OR MIT |
| percent-encoding | 2.3.2 | MIT OR Apache-2.0 |
| petgraph | 0.8.3 | MIT OR Apache-2.0 |
| phf | 0.14.0 | MIT |
| phf_generator | 0.14.0 | MIT |
| phf_macros | 0.14.0 | MIT |
| phf_shared | 0.14.0 | MIT |
| pin-project | 1.2.0 | Apache-2.0 OR MIT |
| pin-project-internal | 1.2.0 | Apache-2.0 OR MIT |
| pin-project-lite | 0.2.19 | Apache-2.0 OR MIT |
| piper | 0.2.5 | MIT OR Apache-2.0 |
| pkg-config | 0.3.34 | MIT OR Apache-2.0 |
| plain | 0.2.3 | MIT/Apache-2.0 |
| png | 0.18.1 | MIT OR Apache-2.0 |
| polling | 3.12.0 | Apache-2.0 OR MIT |
| pollster | 1.0.3 | MIT OR Apache-2.0 |
| polycool | 0.4.0 | MIT OR Apache-2.0 |
| proc-macro-crate | 3.5.0 | MIT OR Apache-2.0 |
| proc-macro2 | 1.0.107 | MIT OR Apache-2.0 |
| profiling | 1.0.18 | MIT OR Apache-2.0 |
| pxfm | 0.2.1 | BSD-3-Clause OR Apache-2.0 |
| quick-error | 2.0.1 | MIT/Apache-2.0 |
| quick-xml | 0.41.0 | MIT |
| quote | 1.0.47 | MIT OR Apache-2.0 |
| r-efi | 7.2.0 | MIT OR Apache-2.0 OR LGPL-2.1-or-later |
| raw-window-handle | 0.6.2 | MIT OR Apache-2.0 OR Zlib |
| read-fonts | 0.46.0 | MIT OR Apache-2.0 |
| redox_syscall | 0.4.1 | MIT |
| redox_syscall | 0.5.18 | MIT |
| redox_syscall | 0.9.5 | MIT |
| rfd | 0.18.0 | MIT |
| rustc_version | 0.4.1 | MIT OR Apache-2.0 |
| rustix | 0.38.44 | Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT |
| rustix | 1.1.6 | Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT |
| rustversion | 1.0.23 | MIT OR Apache-2.0 |
| same-file | 1.0.6 | Unlicense/MIT |
| scoped-tls | 1.0.1 | MIT/Apache-2.0 |
| scopeguard | 1.2.0 | MIT OR Apache-2.0 |
| self_cell | 1.3.0 | Apache-2.0 OR GPL-2.0-only |
| semver | 1.0.28 | MIT OR Apache-2.0 |
| serde | 1.0.230 | MIT OR Apache-2.0 |
| serde_core | 1.0.230 | MIT OR Apache-2.0 |
| serde_derive | 1.0.230 | MIT OR Apache-2.0 |
| serde_json | 1.0.157 | MIT OR Apache-2.0 |
| serde_repr | 0.1.21 | MIT OR Apache-2.0 |
| shlex | 2.0.1 | MIT OR Apache-2.0 |
| signal-hook-registry | 1.4.9 | MIT OR Apache-2.0 |
| simd-adler32 | 0.3.10 | MIT |
| simd_cesu8 | 1.2.1 | Apache-2.0 OR MIT |
| simdutf8 | 0.1.5 | MIT OR Apache-2.0 |
| siphasher | 1.0.5 | MIT OR Apache-2.0 |
| skrifa | 0.49.0 | MIT OR Apache-2.0 |
| slab | 0.4.12 | MIT |
| smallvec | 1.16.6 | MIT OR Apache-2.0 |
| smithay-client-toolkit | 0.19.2 | MIT |
| smol_str | 0.2.2 | MIT OR Apache-2.0 |
| softbuffer | 0.4.8 | MIT OR Apache-2.0 |
| stable_deref_trait | 1.2.1 | MIT OR Apache-2.0 |
| static_assertions | 1.1.0 | MIT OR Apache-2.0 |
| syn | 2.0.119 | MIT OR Apache-2.0 |
| syn | 3.0.10 | MIT OR Apache-2.0 |
| synstructure | 0.14.0 | MIT |
| tempfile | 3.27.0 | MIT OR Apache-2.0 |
| thiserror | 1.0.69 | MIT OR Apache-2.0 |
| thiserror | 2.0.21 | MIT OR Apache-2.0 |
| thiserror-impl | 1.0.69 | MIT OR Apache-2.0 |
| thiserror-impl | 2.0.21 | MIT OR Apache-2.0 |
| tiff | 0.11.3 | MIT |
| tiny-xlib | 0.2.5 | MIT OR Apache-2.0 OR Zlib |
| tokio | 1.54.2 | MIT |
| toml_datetime | 1.1.3+spec-1.1.0 | MIT OR Apache-2.0 |
| toml_edit | 0.25.21+spec-1.1.0 | MIT OR Apache-2.0 |
| toml_parser | 1.1.7+spec-1.1.0 | MIT OR Apache-2.0 |
| tracing | 0.1.44 | MIT |
| tracing-attributes | 0.1.32 | MIT |
| tracing-core | 0.1.37 | MIT |
| tree_magic_mini | 3.2.2 | MIT |
| uds_windows | 1.2.1 | MIT |
| unicode-general-category | 1.1.0 | Apache-2.0 |
| unicode-ident | 1.0.27 | (MIT OR Apache-2.0) AND Unicode-3.0 |
| unicode-properties | 0.1.5 | (MIT OR Apache-2.0) AND Unicode-3.0 |
| unicode-segmentation | 1.14.0 | MIT OR Apache-2.0 |
| uuid | 1.29.3 | Apache-2.0 OR MIT |
| vello_common | 0.4.0 | Apache-2.0 OR MIT |
| vello_cpu | 0.4.0 | Apache-2.0 OR MIT |
| version_check | 0.9.5 | MIT/Apache-2.0 |
| walkdir | 2.5.1 | Unlicense/MIT |
| wasm-bindgen | 0.2.130 | MIT OR Apache-2.0 |
| wasm-bindgen-futures | 0.4.80 | MIT OR Apache-2.0 |
| wasm-bindgen-macro | 0.2.130 | MIT OR Apache-2.0 |
| wasm-bindgen-macro-support | 0.2.130 | MIT OR Apache-2.0 |
| wasm-bindgen-shared | 0.2.130 | MIT OR Apache-2.0 |
| wayland-backend | 0.3.17 | MIT |
| wayland-client | 0.31.15 | MIT |
| wayland-csd-frame | 0.3.0 | MIT |
| wayland-cursor | 0.31.14 | MIT |
| wayland-protocols | 0.32.13 | MIT |
| wayland-protocols-plasma | 0.3.12 | MIT |
| wayland-protocols-wlr | 0.3.12 | MIT |
| wayland-scanner | 0.31.11 | MIT |
| wayland-sys | 0.31.11 | MIT |
| web-sys | 0.3.107 | MIT OR Apache-2.0 |
| web-time | 1.1.0 | MIT OR Apache-2.0 |
| weezl | 0.1.12 | MIT OR Apache-2.0 |
| winapi-util | 0.1.11 | Unlicense OR MIT |
| windows | 0.62.2 | MIT OR Apache-2.0 |
| windows-collections | 0.3.2 | MIT OR Apache-2.0 |
| windows-core | 0.62.2 | MIT OR Apache-2.0 |
| windows-future | 0.3.2 | MIT OR Apache-2.0 |
| windows-implement | 0.60.2 | MIT OR Apache-2.0 |
| windows-interface | 0.59.3 | MIT OR Apache-2.0 |
| windows-link | 0.101.0 | MIT OR Apache-2.0 |
| windows-link | 0.2.1 | MIT OR Apache-2.0 |
| windows-numerics | 0.3.1 | MIT OR Apache-2.0 |
| windows-result | 0.4.1 | MIT OR Apache-2.0 |
| windows-strings | 0.5.1 | MIT OR Apache-2.0 |
| windows-sys | 0.101.0 | MIT OR Apache-2.0 |
| windows-sys | 0.52.0 | MIT OR Apache-2.0 |
| windows-sys | 0.59.0 | MIT OR Apache-2.0 |
| windows-sys | 0.60.2 | MIT OR Apache-2.0 |
| windows-sys | 0.61.2 | MIT OR Apache-2.0 |
| windows-targets | 0.52.6 | MIT OR Apache-2.0 |
| windows-targets | 0.53.5 | MIT OR Apache-2.0 |
| windows-threading | 0.2.1 | MIT OR Apache-2.0 |
| windows_aarch64_gnullvm | 0.52.6 | MIT OR Apache-2.0 |
| windows_aarch64_gnullvm | 0.53.1 | MIT OR Apache-2.0 |
| windows_aarch64_msvc | 0.52.6 | MIT OR Apache-2.0 |
| windows_aarch64_msvc | 0.53.1 | MIT OR Apache-2.0 |
| windows_i686_gnu | 0.52.6 | MIT OR Apache-2.0 |
| windows_i686_gnu | 0.53.1 | MIT OR Apache-2.0 |
| windows_i686_gnullvm | 0.52.6 | MIT OR Apache-2.0 |
| windows_i686_gnullvm | 0.53.1 | MIT OR Apache-2.0 |
| windows_i686_msvc | 0.52.6 | MIT OR Apache-2.0 |
| windows_i686_msvc | 0.53.1 | MIT OR Apache-2.0 |
| windows_x86_64_gnu | 0.52.6 | MIT OR Apache-2.0 |
| windows_x86_64_gnu | 0.53.1 | MIT OR Apache-2.0 |
| windows_x86_64_gnullvm | 0.52.6 | MIT OR Apache-2.0 |
| windows_x86_64_gnullvm | 0.53.1 | MIT OR Apache-2.0 |
| windows_x86_64_msvc | 0.52.6 | MIT OR Apache-2.0 |
| windows_x86_64_msvc | 0.53.1 | MIT OR Apache-2.0 |
| winit | 0.30.13 | Apache-2.0 |
| winnow | 1.0.5 | MIT |
| wl-clipboard-rs | 0.9.5 | MIT OR Apache-2.0 |
| x11-dl | 2.21.0 | MIT |
| x11rb | 0.13.2 | MIT OR Apache-2.0 |
| x11rb-protocol | 0.13.2 | MIT OR Apache-2.0 |
| xcursor | 0.3.12 | MIT |
| xkbcommon-dl | 0.4.2 | MIT |
| xkeysym | 0.2.1 | MIT OR Apache-2.0 OR Zlib |
| yoke | 0.8.4 | Unicode-3.0 |
| yoke-derive | 0.8.4 | Unicode-3.0 |
| zbus | 5.19.0 | MIT |
| zbus-lockstep | 0.5.2 | MIT |
| zbus-lockstep-macros | 0.5.2 | MIT |
| zbus_macros | 5.19.0 | MIT |
| zbus_names | 4.3.5 | MIT |
| zbus_xml | 5.2.1 | MIT |
| zcheapstr | 1.4.0 | MIT |
| zerocopy | 0.8.66 | BSD-2-Clause OR Apache-2.0 OR MIT |
| zerocopy-derive | 0.8.66 | BSD-2-Clause OR Apache-2.0 OR MIT |
| zerofrom | 0.1.8 | Unicode-3.0 |
| zerofrom-derive | 0.1.8 | Unicode-3.0 |
| zlib-rs | 0.6.9 | Zlib |
| zmij | 1.0.23 | MIT |
| zune-core | 0.5.4 | MIT OR Apache-2.0 OR Zlib |
| zune-jpeg | 0.5.15 | MIT OR Apache-2.0 OR Zlib |
| zvariant | 5.15.1 | MIT |
| zvariant_derive | 5.15.1 | MIT |
| zvariant_utils | 4.2.0 | MIT |

## SMAA 1x

[SMAA](https://github.com/iryoku/smaa/tree/71c806a838bdd7d517df19192a20f0c61b3ca29d) by Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro and Diego Gutierrez (2013), MIT. The algorithm and lookup data in `runtime/gfx/vk/smaa/` were obtained through [dkb-pc-recomp](https://github.com/Lucas-blip-png/dkb-pc-recomp/tree/729d5876b8ee46ecade7acff3f3ee7d5f9e3f689/runtime/shaders/smaa), which expresses the area table in decimal. The full license is in `runtime/gfx/vk/smaa/LICENSE.txt`. The Vulkan integration and shader entry points are specific to this project.
