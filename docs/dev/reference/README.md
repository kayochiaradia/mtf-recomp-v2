# docs/dev/reference

One page per subject, each with the same sections: what it is, how it works, what the console does, what we do the
same and where we differ (with the reason and the measurement), the options, how to test it, known problems, the code
files. Source functions that keep a rule of a page say so with `# doc:` / `// doc:` and the page's anchor; the gate
checks those anchors exist.

| File | Subject |
|---|---|
| `launcher.md` | `MTF Recomp.exe` in Rust: its window with Play and the settings, finding the game in a checkout or an installation, the processor, what it passes, the one instance and the job object, what the game reports, the messages, building and testing it. |
| `lifter.md` | The AArch64-to-C lifter and its checks (coverage, differential test, compile check, spin waits). |
| `network.md` | (batch E stage 1) `nifm:u`, `ntc`, `bsd:u`, `sfdnsres` and `ssl`: a console with no internet, real sockets for loopback and the LAN only, name resolution of `localhost`, ssl contexts without a session; the result codes and which are unverified. |
| `layout.md` | Module bases, module kinds (NSO, NRO), the NRO slot, lifting one module alone, the generated-file marker. |
| `build.md` | Building the runtime: the one CPU level (x86-64-v3) and the start-up check, 64-bit only, the runtime kit (the runtime as a static library) and the link-only mode, running, exit codes, options. |
| `install-folders.md` | (installer I1) Where a run reads and writes: a checkout, an installation (its marker `mtf-recomp-install.txt`) or the RecompLauncher's data folder; the installation's defaults (Vulkan, no shader translator); `--folders`; exit code 5. |
| `setup-steps.md` | (installer I3) The step runner `tools/setup/`: where it writes in an installation, the tools and their lookup, a step, keys and resume, stopping and what an interrupted run leaves, the steps, the shader workers' memory rule, the measured table, trying it from a checkout. |
| `setup-events.md` | (installer I3) The runner's JSON event stream, the one code table, the front ends (text, JSON, the RecompLauncher's lines), the exit codes, the RecompLauncher manifest it is made for. |
| `settings.md` | (plano-7 M1) The settings: the one table (`cfg_table.toml`) and its generator, text keys, appliers, checks and capabilities, `settings.toml` (the TOML subset, precedence, where it is, saving), the menu's interface (rows, states, set, restore, the restart and advanced lists). |
| `perf-monitor.md` | The performance monitor over the game (F10): its modes, the frame ring, its sources, what each number means, its look over the court and over the menu, what it costs, what MK8DX's monitor shows that it does not and why. |
| `ui.md` | (plano-7 M2, M3) The settings menu over the game: the overlay interface and its Vulkan implementation, the draw list, text, theme, logo and icon, texts, the menu's model, pages, view, controls and hold on the controllers, the game's pause (focus), the CPU rasteriser of its golden test and doc pictures. |
| `kernel.md` | The kernel: the process, SVCs, results, handles, events, shared memory, GetInfo, time, IPC, crash reports, log, platform, self-tests. |
| `memory.md` | The guest's address space and the memory SVCs. |
| `threads.md` | Threads, virtual cores, core masks and the synchronization SVCs; leaving guest code. |
| `loader.md` | Modules, relocations and import binding, the rtld lookup slot, host functions, SDK overrides, dispatch, the boot sequence. |
| `services.md` | IPC messages and the system services the boot reaches: sm, lm, appletOE, applet storages, acc:u0, aoc:u, system settings, pctl, time, fsp-srv, ldr:ro, hid (pointer), friend:u; services not implemented yet; result modules. |
| `system-surface.md` | Everything the game can ask of the system, read from its code: service names, interfaces, commands, request shapes, SVCs; the `game` and `host` columns of `docs/system-surface.tsv`; blind spots; how to regenerate. |
| `nro-capture.md` | NRR version 1, the capture of the game's NRO. |
| `nro-module.md` | (phase 4) The NRO as a module: setup order, the lifted module and its hash, mapping, the host's rtld, RoModule. |
| `fs.md` | (phase 4) File systems: blob readers, the RomFS image, save file systems, fs results. |
| `archive-42.md` | (phase 4) The archive `42`: the zstd frame, the block index and side file, reading, measurements. |
| `amiibo.md` | (phase 10) `nfp:user`'s tag source, the amiibo dump, the per-figure record, presenting a virtual amiibo. |
| `neural-rendering.md` | DLSS 5: when it runs, its passes, the NGX parameters, how to check it without NVIDIA's file. |
| `mods.md` | The player's mods: loose files over the ones inside `42`; the archive's table and scrambling, how the game is pointed at them, the launcher's page. |
| `saves.md` | (phase 4) Saves and the user account: the store on the host, atomic writes, the user. |
| `nvn-objects.md` | (phase 5a) The NVN2 front end's objects: the object model, the procedure kinds and the driver survey, device and device information, memory pools and sparse mapping, descriptors, textures and their storage, programs. |
| `frame-pipeline.md` | (phase 5a) Recorded commands, command buffers and handles, queues, syncs, the window's 60 Hz pacing, measuring a run. |
| `gfx-backend.md` | (phase 5a) The back-end interface, the null back end and what it changes, capture files and their reader. |
| `vi.md` | (phase 5a) The graphics system's start (`nv::`) and the display (`nn::vi`), as SDK overrides. |
| `input.md` | (phase 5a) hid: the shared memory, sampling, what each device shows, pad scripts, the service's commands. |
| `switch2-bluetooth.md` | Switch 2 controllers over Bluetooth LE: the protocol, the session, the transport on Windows and Linux, how to test. |
| `audio.md` | (phase 5a2) aud:u and the SDK's own renderer server, what it leaves out, auddmg:u, the ADSP, the speaker layout. |
| `audio-sink.md` | (phase 5a2) The audio sinks: null, the output device (WASAPI, PulseAudio), the WAV capture. |
| `fonts.md` | (phase 5a2) pl:u and the built-in fonts: the commands, the shared memory, the project's own font set (decision 0011), the button icons of player 1's controller chosen at the start, the build. |
| `movies.md` | (phase 5a3) `nn::codec`'s video API on the host: the client's layout, the decoder service, events, image pools, sync handles, coverage, measurements. |
| `video-decoder.md` | (phase 5a3) The `VideoDecoder` seam: its contract, libvpx, the scripted decoder, measurements. |
| `sm86-shaders.md` | (phase 5b) The game's shaders: the NVN2 control section, the key the runtime and the translator share, the BNSH walk that finds all 35,045, the static extraction. |
| `sm86-decoder.md` | (phase 5b) The SM86 decoder: the model it reads (the project's own table; a specification only on request, decision 0010), decoding a word, the round trip, a program; what the game uses (81 mnemonics, 139 opcodes). |
| `sm86-table.md` | The project's own SM86 encoding table (decision 0010's follow-up): the file format, operand forms, unlisted bits, choosing the model, how each row was written (from published encoders, or from the game's own words with the measurement that settles it) and which are inferred, the measured comparison with a specification (the owner's two conditions for using it always: no loss, not slower), what is still open. |
| `sm86-translator.md` | (phase 5b) Program to GLSL to SPIR-V: the steps, the program header, attributes, control flow and its check, the instruction families and their rules, the failures the gate accepts. |
| `sm86-interface.md` | (phase 5b) What the Vulkan back end reads beside each module: the key, the description's format (bindings, I/O, state), specialization (options and constants), the device needs. |
| `vk-backend.md` | (phase 5c) The Vulkan back end: device choice, loading Vulkan, its threads, the replay of commands, state, banks and descriptors (the driver's banks), render targets, the window origin, samplers, textures, transfers, the frame trace, a lost GPU, the end of a run. |
| `vk-caps.md` | (phase 5c) The capability table: required and optional rows and their fallbacks, shader needs, host import, viewport limits, the verdicts measured. |
| `memory-budget.md` | The memory and CPU accounts: host RAM by row, GPU memory per heap beside the driver's count, CPU time per thread, idle wake-ups; how to measure a change; measurements. |
| `profiler.md` | The sampling profiler (`--prof`): how a thread is sampled on Windows and Linux, frame windows and slow frames, the file, reading a profile with `tools/perf/prof_report.py`, what it costs (measured). |
| `vk-memory.md` | (phase 5c) Device memory, upload arenas, the game's pools on the GPU: import, mirrors, copy mode; measurements. |
| `vk-pipelines.md` | (phase 5c) Dynamic state and the pipeline key, layouts, module variants, the pipeline cache on disk; creation measured. |
| `vk-shaders.md` | (phase 5c) Translated modules by key: folders, interface files, loading, a shader not translated yet. |
| `vk-formats.md` | (phase 5c) NVN formats as Vulkan's, ASTC on the CPU, the block-linear order. |
| `latency.md` | Low latency: Reflex, Anti-Lag 2 or own pacing behind one interface; where each marker and the sleep sit, what yields to what, off untouched, live change, tests. |
| `vk-present.md` | (phase 5c) Presenting: frame images, the window, the present mode (FIFO by default), frame pacing, screenshots, frame statistics; frame times measured; (plano-7 M3) the present mode and full screen changed while the game runs. |
| `vk-framegen.md` | Frame generation by optical flow on any GPU: the search and synthesis, how many pictures and when each is shown, cuts, split screen, what it costs. |
| `window.md` | (plano-10) The window on the desktop: opening in front (`window-focus`), the pointer hidden (`cursor-hide`), the display kept awake (`keep-awake`), the executable's manifest (per-monitor DPI, UTF-8). |
| `replay.md` | (phase 5c) Replaying a capture without the game; the `gfx-vk-replay` self-test; a 600-frame replay measured. |
- [setup-program.md](setup-program.md) describes the interactive installer and headless entry points.
- [release-package.md](release-package.md) describes the package a player installs from and how it is assembled.
