# runtime/tests

(Phase 3, 4, 5a) The runtime's self-tests: `mtf-recomp --selftest[=NAME]`, or `mtf-recomp-selftest` from the no-game build
(`tools/build/build.py --no-game`), which the gate runs in both CPU variants. They run in the same process setup as
the game (kernel, memory, a heap) with no game files. Reference: `docs/dev/reference/kernel.md#self-tests`.

| File | Tests |
|---|---|
| `selftest.c/.h` | The runner (groups, `CHECK`, guest-side helpers: `st_svc`, `st_alloc`, `st_call` for a service command, `st_folder` for a scratch folder beside the executable, guest workers as host functions); the self-tests' language is `fr-CA` and their saves go to `selftest-saves`; before the tests, each settings row that applies at once without its module's applier counts as a failure |
| `test_app.c` | (plano-10) The composition root's rules: `window-cursor-rule`, `window-awake-rule` (the desktop's pointer and keep-awake rules), `window-manifest` (the executable runs per-monitor DPI aware v2 with the UTF-8 code page, Windows), `window-appliers`, `watchdog-hang-rule` (the hang rule: before the first frame, the settings menu, a sleep gap, a new frame, `--hang 0`); `docs/dev/reference/window.md#how-to-test-it`, `docs/dev/reference/build.md#the-watchdog` |
| `test_account.c` | `mem-account` (rows and parts, a range measured by the report, the system's figures), `cpu-account` (an ended thread's CPU time kept, a wait site's counts) |
| `test_prof.c` | `prof-sample` (the platform's rounds: a busy thread's chain names its function and both callers, a waiting thread is not stopped), `prof-file` (the profiler end to end: the file read back, threads, frames, modules; a slow-frame window keeps only its samples; what sampling every 1 ms costs a busy thread) |
| `test_base.c` | `sha256` (FIPS 180-4 vectors), `ticks` (31.25 MHz), `sleep` |
| `test_memory.c` | `memory-physical`, `memory-heap-query`, `memory-permission`, `memory-map-stack`, `memory-map-from-data`, `memory-shared` |
| `test_sync.c` | `handles-events`, `events-cancel-debug`, `mutex`, `condvar`, `arbiter` |
| `test_threads.c` | `threads` (create, start, exit, priorities, core masks and a move off an excluded core, TLS) |
| `test_guest.c` | `synthetic-guest`: the lifted program of `tools/build/synth_guest.py` |
| `test_ipc.c` | `ipc` (a test service: TIPC, CMIF, domains, clones, user buffers), `ipc-time`, `ipc-pctl` |
| `test_fs.c` | `fs-romfs-map`: the RomFS map reader, unread pieces, gaps; (phase 5a2) `fs-data-storage`: `fsp-srv` serving an image as the game's data storage |
| `test_blob.c` | `blob-file`, `blob-zidx`: a file range; a block index written by hand (raw, RLE, side records), threads, damaged indexes |
| `test_saves.c` | `saves-platform-files`, `saves-paths`, `saves-store`, `saves-commit-wait`, `saves-fsp-srv`: the platform's file calls, path rules, the save store and its journal, the wait for a commit under way (closing the window), `fsp-srv` 51 and the save's file system |
| `test_services.c` | `services-account`, `services-aoc`, `services-applet-storage`, `services-application`, `services-boot`, `services-language`, `services-pl` |
| `test_system.c` | `services-prepo`, `services-csrng`, `services-ectx`, `services-nsd`, `services-time-clocks`: the small system services, each driven through its IPC interface as the SDK's client drives it |
| `test_nfp.c` | `services-nfp`, `services-nfp-tag`: `nfp:user` with its manager, the device state machine, the events, the commands that need a tag, and with a virtual amiibo presented: found, mounted, written, removed |
| `test_amiibo.c` | `amiibo-dump`, `amiibo-record`, `nfc-source`: the dump parser, the per-figure record file, the tag source with its listeners and the development trigger; also builds the synthetic dump the other tests use |
| `test_audio.c` | (phase 5a2) `audio-layout`, `audio-wav`, `audio-null-sink`, `audio-adsp`, `audio-transfer-memory`, `audio-auddmg`, `audio-aud`: the speaker layout, the WAV header, the null sink's clock, the ADSP's DeviceSink output and queue depth, transfer memory between the two processes, the audio services |
| `test_ro.c` | `ro-checks`, `ro-session`, `ro-map-code`: ldr:ro's checks and command order, the code mapping |
| `test_gfx.c` | (phase 5a) `gfx-nvn-pools`, `gfx-nvn-submit`, `gfx-nvn-programs`, `gfx-nvn-window`, `gfx-capture`, `gfx-sdk-overrides`, `gfx-nvn-procs`: the NVN2 front end through its host procedures on the null back end, inside a capture read back record by record; the `nv::`/`nn::vi` overrides; the procedure table |
| `test_input.c` | (phase 5a) `input-pad-script`, `input-hid-shmem`, `input-hid-service`: pad scripts, hid's shared memory read with the SDK's protocol, every hid command, friend:u |
| `test_vk.c` | (phase 5b) `gfx-vk-swizzle`, `gfx-vk-replay`, `gfx-vk-import`: the Vulkan back end on a device (skipped with the reason without one): the block-linear order, a synthetic capture replayed and read back, imported pools (`docs/dev/reference/vk-backend.md#how-to-test-it`) |
| `test_settings.c` | (plano-7 M1) `settings-toml`, `settings-precedence`, `settings-bad-values`, `settings-round-trip`, `settings-unknown-kept`, `settings-not-written`, `settings-visibility`, `settings-appliers`, `settings-checks`, `settings-restore`, `settings-lists`, `settings-menu`, `settings-unreadable` (a made-up table), `settings-live-rows`, `settings-players`, `settings-next-start` (the run's own table: live rows' appliers, the modules' checks, persistence to a second start), `settings-old-names` (an option's old name: command line, environment, file); `docs/dev/reference/settings.md#how-to-test-it` |
| `test_ui.c` | (plano-7 M2, M3) `ui-golden` (the CPU drawing of a fixed scene against `docs/images/ui-golden.png`, tolerant), `ui-menu` (the menu's model on the run's table: tabs, rows, defaults, the two questions, a link, a refusal's text), `ui-input` (keys, buttons, the mouse to actions; repeat), `ui-mailbox` (the overlay's three-copy hand-over), `ui-appliers` (each live row reaches its module; restore); `docs/dev/reference/ui.md#how-to-test-it` |
| `test_vk_parts.c` | `gfx-vk-spirv`: the Vulkan back end's parts that need no GPU: a module variant's demoted input starting at (0, 0, 0, 1) (`docs/dev/reference/vk-pipelines.md#how-to-test-it`) |
| `test_present.c` | `present-mode`: the present mode picked for each setting from the modes a made-up surface offers, and why; `present-precise-wait`: the precise sleep never early and on the deadline; `present-slots`: the window's 60 Hz slots on a made-up clock; `docs/dev/reference/vk-present.md#how-to-test-it` |
