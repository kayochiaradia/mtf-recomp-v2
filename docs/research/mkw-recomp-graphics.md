# What phase 5a took from mkw-recomp's graphics

Read 2026-12-07 for phase 5a (the NVN2 front end, the null back end, the capture, `nv::`/`nn::vi`, hid). Facts about the
sources and what was done with them. The rules that resulted are in `../dev/reference/` (`nvn-objects.md`,
`frame-pipeline.md`, `gfx-backend.md`, `vi.md`, `input.md`), and the choice is in `../decisions/0007-graphics-at-nvn2.md`.

## Sources

| Project | Where | Commit | Licence | Use |
|---|---|---|---|---|
| mkw-recomp (Mario Kart World on PC) | https://github.com/adriadam10/mkw-recomp, local copy read-only | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT, Copyright (c) 2026 Adrià | code ported and ideas (below) |
| MacNativeGames d2r_gfx `gfx/nvn/nvn_tex.c` | via mkw-recomp `runtime/gfx/nvn/tex/nvn_tex.c` | b75be8cf | MIT, Copyright (c) 2026 jhaizhou | the texture layout, through mkw-recomp only |
| deko3d `source/dk_image.cpp` | via d2r_gfx | (as d2r_gfx took it) | zlib, Copyright (C) 2018-2020 fincs | the texture layout's origin; its notice is kept in `nvn_layout.c` |
| h1k421 `nvn.h` | via mkw-recomp `runtime/gfx/nvn/procs/nvn.h` | 6de36c19 | MIT, Copyright (c) 2020 h1k421 | NVN types and signatures, copied unchanged |
| nxnative | local notes (`docs/reference/services.md`, `nvn-objects.md`, `audio.md`) | read 2026-12-07 | (facts only, by the project's rule) | facts: `QueryDisplayBufferMaxResolution`'s tiers (0 720p .. 3 2160p), the six-axis handle's style index (3 full key .. 7 right), "host records must fit the game's SDK object sizes", no Switch 2 value known for the driver's device-information items, the audio renderer on the CPU (`CreateAudioRendererManagerByDfc`) |
| switchbrew | https://switchbrew.org | read 2026-12-07 | wiki | "HID services" (command ids and arguments, `NpadButton` bits, the default hold type and assignment mode), "Friend services" (command ids). No code |
| Longshot | `build/reference/longshot` | 802ab11 | GPL-3 | not used in this phase |

## What was taken, and how

| Our file | From mkw-recomp | How |
|---|---|---|
| `runtime/gfx/nvn/nvn.h` | `runtime/gfx/nvn/procs/nvn.h` (h1k421) | copied unchanged (the same text, line endings aside) |
| `runtime/gfx/nvn/nvn_layout.c`, `nvn_layout.h` | `runtime/gfx/nvn/tex/nvn_tex.c` (d2r_gfx, deko3d) | ported: our names; the minimal-layout comparison always on (mkw-recomp's default); the packaged layout comes from the driver's builder field |
| `runtime/gfx/nvn/nvn_shader.c` | `runtime/gfx/nvn/procs/nvn2.c` | ported: the program key, `sha256(control section + code trimmed as its tools/shaders cut it)`, so a later translation names shaders the same way |
| `runtime/gfx/nvn/nvn_pool.c` | `runtime/gfx/nvn/api/nvn_api.h` | fact: `NVNmappingRequest` is `{physical pool, physical offset, virtual offset, size, storage class, pad}`, 0x28 bytes, as mkw-recomp reads it on another NVN2 game; every request is checked here before any mapping changes |
| `runtime/gfx/nvn/nvn_texture.c` | (its texture builder) | fact: the storage class, 0 for a buffer texture and 1 otherwise; the driver asks the GPU (`nvn-objects.md#known-problems`) |
| `runtime/gfx/nvn/nvn_cmdbuf.c` | `runtime/gfx/nvn/api/nvn_api_cmd.c` | idea: commands recorded in host memory, a command handle is the host address of its recording, retired when the game reuses the control memory, called handles inlined; the record format and the memory accounting are new. Since 2026-12-23 also its rule for the command-memory callback (called only by a buffer without command memory, @ f2789d61) |
| `runtime/gfx/nvn/nvn_window.c` | `runtime/gfx/nvn/api/nvn_api_obj.c` (present pacing) | idea: a host 60 Hz clock with present slots; the code is new |
| `runtime/gfx/backend/gfx_null.c` | `runtime/gfx/nvn/host/gfx_null.c` | idea and the list of effects the CPU can see (event signals, counter and value reports, buffer copies and fills, uniform updates); written for this back-end interface |
| `tools/survey/nvn_driver.py` | `tools/gpu/nvn2_procs.py`, `tools/gpu/nvn1_devinfo.txt` | the table's shape (names without `nvn` as u32 offsets from a name pool, a parallel table of relocated pointers) as an idea, the code new; the NVN1 device-information values as data, for the 17 items the driver fills from the GPU |

## What was written new, and why

| Subject | mkw-recomp | Here | Why |
|---|---|---|---|
| Procedures | a host function for every name, with weak traps (`procs/nvn_procs.c`) | three kinds (`nvn_procs.c`): 381 of the driver's own pure procedures run as lifted `sdk` code (D), 272 host functions (H), 73 traps (T), from the driver's table | decision 0003 (the SDK's own code first): the pure accessors read and write exactly the console's layout, and `tools/survey/nvn_driver.py` proves they are pure |
| Host records | the whole record inside the guest object | a tag in the guest object, the record in a host table (`nvn_obj.c`) | the record never outgrows the SDK's object size, and copies of an object find their record |
| Commands | one C function and one payload struct per command (`nvn_api_cmd.c`, `nvn_obj.h`) | one recorder and decoder driven by each command's signature (`nvn_cmdrec.c`, 128 signatures) | one description shared by the recorder, every back end and the capture reader |
| SDK overrides | a linker section per object file (`host.h` `RT_OVERRIDE`) | tables the composition root adds (`runtime/core/loader/override.c`) | a self-test sees every entry with its reason and test |
| Device information | NVN1 values | the driver's own `nvnDeviceGetInteger` run in Unicorn for each item; NVN1 values only for the 17 items the driver fills from the GPU | the answers are this driver's, not another version's |
| Capture | (none) | the capture decorator and file format (`gfx_capture.c`), read by `tools/gfx/capture_read.py` | a back end can run the game's frames again without the game |

## Not taken

- mkw-recomp's Vulkan back end, present thread and frame generation: the Vulkan phase (5c).
- Its SM86 shader translator: phase 5b.
- Anything of its audio, display or input: `nn::vi` is an SDK override written from the SDK's behaviour, and `hid` is
  a service at the IPC boundary (decision 0004) writing the shared-memory format this SDK's own code sets up.
