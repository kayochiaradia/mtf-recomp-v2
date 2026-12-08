# runtime

(Phases 3 to 10.) What plays the console for the generated C: CPU state and indirect calls, kernel and SVCs, memory
layout, the system services at the IPC boundary, NVN2 over Vulkan, audio, movies, input. Ported module by module from
mkw-recomp with source and commit in `THIRD_PARTY_NOTICES.md` (phase 3: `docs/research/mkw-recomp-runtime.md`).

Layers, each including headers only from the layers below it (`ARCHITECTURE.md` section 3):
`app` -> `sdk` -> `core` -> `cpu` -> `platform`.

| Folder | Contents |
|---|---|
| `app/` | (phase 3) The composition root: the CPU check and `main`, options, log, watchdog, self-tests or boot. |
| `ui/` | (plano-7 M2, M3) The settings menu over the game: its draw list, text, theme, logo, model, pages, view, controls, the CPU rasteriser of its golden test and doc pictures, its thread (`ui/README.md`, `docs/dev/reference/ui.md`). The top layer: it reads `core`, `input` and the overlay interface of `gfx/backend`. |
| `gfx/` | (phase 5a) The NVN2 front end (the runtime is the game's graphics driver), the back-end interface, the null back end and the capture; (plano-7 M2) the overlay interface the settings menu draws through (`backend/gfx_overlay.c/.h`) and its Vulkan implementation (`vk/vk_overlay.c`); the Vulkan settings applied at once (`vk/vk_live.c`). |
| `sdk/` | (phase 3, 4, 5a, 5a2) The system services at the IPC boundary (sm, lm, appletOE, acc:u0, aoc:u, pctl, time:u, fsp-srv, ldr:ro, hid, friend:u, aud:u, auddmg:u, pl:u), IPC messages and sessions, the RomFS and saves; the SDK overrides by name (`nv::`, `nn::vi`). |
| `nfc/` | (phase 10) The NFC readers' tag source: the amiibo dump parser, the per-figure record and the virtual amiibo `nfp:user` reads (`docs/dev/reference/amiibo.md`). |
| `input/` | (phase 5a) hid's shared memory and its sampling; the controller device (a scripted Pro Controller). |
| `audio/` | (phase 5a2) The ADSP below the SDK's own renderer server (`nn::audio::dsp` overrides), the speaker layout, the audio sinks (null, device, WAV capture). |
| `core/` | (phase 3) Kernel (SVCs, handles, threads on six virtual cores, synchronization, IPC sessions), memory, loader and boot, log and options. |
| `cpu/` | (phase 2) The guest CPU state and the helpers the generated C includes: memory access, atomics and exclusives, flags, FP/SIMD; (phase 3) dispatch tables, host functions, guest setjmp, the function profiler. |
| `platform/` | (phase 3) Windows and Linux behind `platform.h`: threads, locks, time, fixed-address memory, faults, files. |
| `tests/` | (phase 3) The runtime's self-tests (`--selftest`), run by the gate in both CPU variants without the game. |

Build: `tools/build/build.py` (`docs/dev/reference/build.md`). State of phase 5a2: `mtf-recomp` boots the game through
its graphics (null back end: no window), controllers, audio renderer and built-in fonts, presents 73 to 75 frames at 60 Hz,
and stops at 1.63 s in the movie decoder (`nn::codec::video`, which needs the graphics system's video session;
`docs/dev/game/boot.md#the-stop`).
