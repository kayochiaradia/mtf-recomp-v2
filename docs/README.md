# docs

The project's documentation (AGENTS.md, "Documentation"). Nothing of the game here: no screenshots, code or data
from it; counts measured on it are fine.

| File | Contents |
|---|---|
| `coverage.tsv` | One row per name the game uses (symbol, kind, namespace, state, where, test, note); `kind` is `import` (the names the game imports, generated and merged by `tools/coverage/make.py`), `svc` (the kernel's SVCs), `ipc` (a service command the host answers: `<interface>#<command id>`, the port name as namespace), later `nvn`. Checked by `tools/gate.py`. |
| `system-surface.tsv` | One row per command the SDK's clients can send on the services the game may open (service, interface, command, name, request, game, host): whether the game's imports lead to it and whether this host answers it. Written by `tools/survey/surface.py`; the gate keeps `name` and `host` true (`dev/reference/system-surface.md`). |
| `dev/` | For developers: `setup.md` (from nothing to the boot on this machine), `developing.md` (the everyday loop: build, self-tests, run, measure, debug), `symptoms.md` (fixed bugs: what was seen, first check, cause, fix), `reference/` (one page per subject) and `game/` (what was learnt about the game, as facts). |
| `dev/reference/` | Every reference page is listed in [its own index](dev/reference/README.md); some are summarised below. |
| `dev/reference/launcher.md` | `MTF Recomp.exe`, the program the player double-clicks, in Rust (`launcher/`): its window with the game's settings, the two layouts, the processor, what it passes, one instance and the job object, what the game reports, the messages, building and testing. |
| `dev/reference/lifter.md` | The lifter (AArch64 to C): discovery, instruction classes, memory order, pointer authentication, MTE, system registers, traps, spin waits; the coverage tool, the differential test, the compile check. |
| `dev/reference/layout.md` | Module bases, the NSO and NRO kinds behind one loader, the NRO slot, lifting one module alone, the generated-file marker. |
| `dev/reference/build.md` | (phase 3) The build, the one CPU level (x86-64-v3, decision 0016) and the start-up check, 64-bit Windows 10/11 only, running and exit codes, options, build times. |
| `dev/reference/kernel.md` | (phase 3) The process, the SVC table, results, handles, events, shared memory, GetInfo, the tick, IPC sessions, crash reports, the log and the boot report, the platform layer, the self-tests. |
| `dev/reference/memory.md` | (phase 3) The guest's regions, host memory and lazy commit, heap, physical memory, stack moves, module pages, kernel pages, shared memory, QueryMemory, GetInfo's memory ids. |
| `dev/reference/threads.md` | (phase 3) Threads, the six virtual cores, core masks, WaitSynchronization, mutexes and condition variables, the address arbiter, leaving guest code. |
| `dev/reference/loader.md` | (phase 3, 5a) NSO loading, relocations and import binding, the rtld lookup slot, host functions, SDK overrides, dispatch, the game glue, the boot sequence. |
| `dev/reference/services.md` | (phase 3, 4, 5a) IPC messages and control requests, and each service the boot reaches with its commands (hid and friend:u since 5a, nfp:user since phase 10); result modules. |
| `dev/reference/system-surface.md` | The system surface found without running the game: service names, interfaces, commands and request shapes read from `sdk`, what the game's imports lead to, what the host answers, the blind spots, how to regenerate `system-surface.tsv`. |
| `dev/reference/nro-capture.md` | (phase 3) NRR version 1, the capture of the game's NRO and its checks. |
| `dev/reference/nro-module.md` | (phase 4) The NRO lifted and mapped at run time: setup order, its hash, mapping, the host's rtld, RoModule. |
| `dev/reference/fs.md` | (phase 4) Blob readers, the RomFS image, save file systems, fs results. |
| `dev/reference/archive-42.md` | (phase 4) The archive `42` read through a block index and a side file; measurements. |
| `dev/reference/mods.md` | The player's mods: loose files over the ones inside `42`; the archive's table and scrambling, how the game is pointed at them, the launcher's page. |
| `dev/reference/saves.md` | (phase 4) Saves as host folders with atomic commits; the user account. |
| `dev/reference/nvn-objects.md` | (phase 5a) The NVN2 front end: object model, procedure kinds and the driver survey, device information, memory pools, descriptors, textures, programs. |
| `dev/reference/frame-pipeline.md` | (phase 5a) Recorded commands, command buffers, queues, syncs, presenting at 60 Hz, measuring a run. |
| `dev/reference/gfx-backend.md` | (phase 5a) The back-end interface, the null back end, capture files and their reader. |
| `dev/reference/vi.md` | (phase 5a) `nv::` and `nn::vi` as SDK overrides: the graphics system's start, the display and its layers. |
| `dev/reference/input.md` | (phase 5a) hid: shared memory, sampling, devices, pad scripts, the service. |
| `dev/reference/switch2-bluetooth.md` | Switch 2 controllers over Bluetooth LE: the protocol, the session, the transport on Windows and Linux, how to test. |
| `dev/reference/audio.md` | (phase 5a2) `aud:u` served by the SDK's own renderer server on the system process, what it leaves out, `auddmg:u`, the ADSP at `nn::audio::dsp`, the speaker layout. |
| `dev/reference/audio-sink.md` | (phase 5a2) The audio sinks: null, the output device (WASAPI, PulseAudio), the WAV capture. |
| `dev/reference/amiibo.md` | (phase 10) `nfp:user`'s tag source, the amiibo dump, the per-figure record, presenting a virtual amiibo. |
| `dev/reference/fonts.md` | (phase 5a2) `pl:u` and the built-in fonts: the project's own font set and the button icons of player 1's controller. |
| `dev/reference/neural-rendering.md` | DLSS 5: when it runs, its two passes, the NGX parameters, how to check it without NVIDIA's file. |
| `dev/reference/vk-backend.md` | (phase 5c) The Vulkan back end: device, threads, the replay of commands, banks and descriptors, textures, the frame trace, a lost GPU; with `vk-caps.md` (the capability table), `vk-memory.md` (pools: import, mirrors, copies), `vk-pipelines.md`, `vk-shaders.md`, `vk-formats.md`, `vk-present.md` (window, screenshots, frame statistics) and `replay.md` (captures replayed without the game). |
| `dev/game/audio.md` | (phase 5a2) The renderer the game opens, what it sends, its channels, the capture's measurements. |
| `dev/game/boot.md` | (phase 3, 4, 5a) The game's boot to the audio service, measured: the sequence, graphics and input, the stop, `main`'s imports entered. |
| `dev/game/engine.md` | (phase 4) The game's modules, the libraries its NRO imports, the graphics path, its threads. |
| `dev/game/rendering.md` | (phase 5a, 5c) What the game asks of NVN: procedures, the window, pools, command buffers, its shaders; the pictures with the Vulkan back end (shadows, the grass, render conditions). |
| `dev/game/amiibo.md`, `controls.md`, `match.md`, `movies.md`, `routes/` | What the game does with amiibo, controllers, a match and its movies; the controller routes used in test runs. |
| `tested/` | (phase 5c) What ran on which machine, GPU and driver, with the result; what was not tested. |
| `decisions/` | Decision notes (ARCHITECTURE.md section 12): 0001 guest address = host address, 0002 the NRO captured at setup, 0003 the SDK lifted first, 0004 services at the IPC boundary, 0005 saves as host folders with a commit journal, 0006 the archive `42` through a block index, 0007 graphics at the NVN2 API, 0008 the audio boundary, 0009 movies at the codec API, 0010 the SM86 encoding specification, 0011 the project's own font set, 0012 virtual amiibo without Nintendo's keys, 0013 the settings table as data, 0014 the launcher in Rust (and the stage-2 window candidates), 0015 the shipped pipeline list, 0016 one CPU level, 0017 and 0018 the setup window, 0019 the launcher window. |
| `research/` | What was read in other projects, with source, commit and licence. |
| `research/mkw-recomp-lifter.md` | What phase 2 took from mkw-recomp's lifter (and its totk-pc-recomp and LAS Recomp origins), what changed and why, where its shape was kept. |
| `research/mkw-recomp-runtime.md` | (phase 3) What phase 3 took from mkw-recomp's runtime, and the facts read in Atmosphère, switchbrew, libnx, nxnative and Ryujinx. |
| `research/mkw-recomp-graphics.md` | (phase 5a) What phase 5a took from mkw-recomp's graphics (and its d2r_gfx, deko3d and h1k421 origins), what was written new and why, the facts read in nxnative and switchbrew. |
| `research/audio-fonts-references.md` | (phase 5a2) What phase 5a2 read in mkw-recomp, nxnative, Longshot, mesosphere and Ryujinx for audio, transfer memory and fonts (facts and ideas; no code copied). |
| `research/atmosphere-ro.md` | (phase 4) What phase 4 read in Atmosphère (ro, fs results; GPL-2, behaviour and values only), switchbrew, libnx and mkw-recomp's graphics path; the licence note. |
| `research/own-fonts.md` | The fonts the set is made from (Noto, OFL), the tools, the facts read about the console's fonts and the game's font engines. |
| `research/vulkan-backend-5c.md` | (phase 5c) What the Vulkan back end took from mkw-recomp (IABS, ASTC, pool import), the facts read in nxnative, and the old project's pictures, notes and patches checked against measurements here. |
| `user/` | (phase 5a2, 5c) For players: `launcher.md` (double-click `MTF Recomp.exe`), `audio.md` (output, speaker layout, no sound, recording), `fonts.md` (the system fonts and button icons), `account.md`, `amiibo.md`, `graphics.md` (the picture, the window, the present mode, choosing a GPU), `installing.md`, `controllers.md`, `multiplayer.md`, `mods.md`, `perf-monitor.md`, `settings.md` (generated). |
| `images/` | Where the documentation's PNGs live: the logo, pictures of our menus and windows and diagrams, never game screenshots. |

Still to come, as their phases write them: `dev/standards.md`.
