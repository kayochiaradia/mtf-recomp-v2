# The game's boot, to the main menu

What Mario Tennis Fever 1.1.1 does from its first instruction until `main`'s boot stub hands the game's NRO to `nn::ro`
(setup's capture ends there), then, in a build with the NRO lifted, through the start of its graphics and input (phase
5a: the NVN2 front end, `docs/decisions/0007-graphics-at-nvn2.md`), its audio renderer and built-in fonts (phase 5a2),
until its movie player starts the video decoder, which needs a part of the graphics system this host does not boot
(the phase 5a2 stop); then (phase 5a3) through the title movie, the title screen and the start of the tutorial to the
main menu, which it holds with its movies until the run ends (`Phase 5a3: to the main menu`). As the runtime measures
it (`fnprof` and the run's log). Measured on an Intel Core i9-11900K,
64 GB, GeForce RTX 5080 (driver 32.0.16.2147, unused: no GPU work yet), Windows 11 Pro 26200, `avx2` build, 2026-12-06
(to the capture) and 2026-12-07 (after it), tree not committed; the `noavx2` build the project had then (removed by
decision 0016) followed the same path and stopped at the same command. Times are seconds from process start; they move by a few milliseconds between runs, and the counts of
the lock SVCs move by a few with thread timing.

## Sequence

| Time | Thread | What happens | Log |
|---|---|---|---|
| 0.000-0.083 | host | NPDM, address space, `main` and `sdk` loaded and linked, the rtld slot, 49,496 lifted functions in the dispatch tables (`docs/dev/reference/loader.md`) | `boot: 2 modules loaded and linked` |
| 0.0836 | main (prio 44, core 0) | `nn::init::Start(0x8000, 0, three rtld callbacks)` | `boot: main thread enters nn::init::Start` |
| 0.0842 | main | the SDK's start: 31 GetInfo (entropy, regions, memory sizes), QueryMemory walks, the "modules linked" callback | `kernel: GetInfo ...` |
| 0.0847 | main | `sm:` (ConnectToNamedPort, RegisterClient), `lm` OpenLogger; the SDK's allocator maps its first physical memory in the alias region | `sm: GetServiceHandle "lm"` |
| 0.0849 | main | `nn::oe::Initialize`: `appletOE` OpenApplicationProxy2 and the AM interfaces; a thread is created (prio 28, core 5, its stack moved into the stack region by MapMemory) and started; the first WaitSynchronization; messages 15 and 1 delivered; focus handling, out-of-focus suspending, screen sharing audio set | `appletOE: message 15 delivered` |
| 0.0855 | main | `aoc:u` and `ectx:aw` opened (no command); `pctl` CreateServiceWithoutInitialize + Initialize; `time:u` time zone service and the time shared memory mapped | `time: clocks set from the host's wall clock` |
| 0.0858 | main | `nn::oe::SetCpuBoostMode` (AM 66, mode 2) | `appletOE: CPU boost mode 2` |
| 0.0915 | main | module initializers: `main` DT_INIT (7 init_array entries), `sdk` DT_INIT (91); RELRO protected (SetMemoryPermission, SetMemoryAttribute) | `boot: module initializers done` |
| 0.0922 | main | `nnMain`: six worker threads (prio 47, one per core 0-5, same entry), a barrier; `fsp-srv` SetCurrentProcess, GetGlobalAccessLogMode | `kernel: CreateThread ... prio 47 core 0..5` |
| 0.0929 | main | `nn::ro::Initialize`: `ldr:ro` RegisterProcessHandle | `ldr:ro: RegisterProcessHandle` |
| 0.0934 | main | `nn::fs::MountRom`, OpenFile/GetFileSize/ReadFile/CloseFile of `.nrr/nrr.nrr`: `fsp-srv` 200 and `IStorage` reads | `romfs: image of 0x1e71cc598 bytes in 4 pieces` |
| 0.093-0.104 | workers | the six workers unpack the NRO into alias memory, synchronised by the SDK's mutexes, condition variables and barrier (ArbitrateLock/Unlock, WaitProcessWideKeyAtomic, SignalProcessWideKey), then exit | `svc: first 0x0a ExitThread` |
| 0.1042 | main | `nn::ro::RegisterModuleInfo` with the NRR (version 1, one hash); worker stacks unmapped (UnmapMemory), threads destroyed | `ldr:ro: RegisterModuleInfo: NRR version 1` |
| 0.1087 | main | `nn::ro::GetBufferSize`, `nn::ro::LoadModule`: `svcBreak(0x80000003)` (PreLoadDll, a debugger notification: execution goes on), then `ldr:ro` MapManualLoadModuleMemory | `kernel: Break notification 0x80000003` |
| 0.109-0.192 | main | setup's build (no NRO lifted): the capture: SHA-256 of 24,764,416 bytes, both NRR checks, the file written | `ldr:ro: NRO captured: 24764416 bytes ... yes ... yes` |
| 0.192 | main | setup's build: process exit 0 | `kernel: process exit 0: the NRO was captured` |

Totals to the capture: 1,186 to 1,190 distinct guest functions entered (thread timing decides a few contention paths)
(`build/logs/<run>-calls.tsv`), 23 distinct SVCs (about 240 calls), 44 distinct IPC commands in 8 services plus control
requests (`docs/dev/reference/services.md`), 7 threads created besides the main thread, 21 MapPhysicalMemory calls.

## After the NRO

A game build (the NRO lifted, `docs/dev/reference/nro-module.md`) goes on from `MapManualLoadModuleMemory`. Times from
the run of 2026-12-07 00:47:53 (`avx2`); the run's threads are named by their host thread id in the log.

| Time | Thread | What happens | Log |
|---|---|---|---|
| 0.1204-0.2148 | main | the NRO's SHA-256, the checks, the NRO and its `.bss` moved into the slot `nro0`, sealed, its 60,959 lifted functions added to the dispatcher | `boot: nro0: the game's NRO mapped at 0x7001e00000` |
| 0.2148 | main | `svcBreak(0x80000004)` (PostLoadDll, a notification); `LoadModule` relocates the NRO, runs its DT_INIT (`nro0+0x1000`: the game's static constructors, among them 10 `nn::hid::VibrationTarget`, 22 `VibrationMixer`, 22 `VibrationNode`, 20 `VibrationNodeConnection`), `RoModule::BindVariables` twice | `kernel: Break notification 0x80000004` |
| 0.2232 | main | `main`'s import `Abort_()` (`_Z6Abort_v`, the NRO's only export, 20 bytes) is called: bound lazily through the SDK's LookupGlobalManual. It is the game's entry: what follows runs under it | `rtld: _Z6Abort_v bound to 0x7002ffa810 (1 slot)` |
| 0.2232 | main | `nn::os::GetHostArgc/Argv`, `fesetround`, `std::set_terminate`; `nn::oe::SetCpuBoostMode` (66, mode 2) again; 6 threads (prio 42, cores 1, 2, 0, 1, 2, 0, one entry) and 2 more (prio 43, core 0) | `appletOE: CPU boost mode 2` |
| 0.2268 | a game thread | `nn::account::Initialize` (acc:u0 160), `TryOpenPreselectedUser`: `nn::applet::TryPopFromApplicationParameterChannel` (appletOE PopLaunchParameter, an applet storage read), IsUserAccountSwitchLocked; `nn::account::OpenUser`: `nn::aoc::CheckAddOnContentMountStatus` (aoc:u 50), GetBaasAccountManagerForApplication; `GetUserId` | `sm: GetServiceHandle "acc:u0"` |
| 0.2272 | the same | `nn::oe::GetDesiredLanguage`; the performance-mode, operation-mode and graphics-scale notifications enabled; `GetCurrentGraphicsScale` (scale 0), `GetPerformanceMode`, `GetOperationMode` (the mode-change event attached first); the thread exits | `settings: system language pt-BR` |
| 0.2325 | another | `nn::oe::GetDisplayVersion`; 10 threads (2 of prio 29, 2 of 34, 6 of 44, all on core 0) | `ipc: first ... cmd 23 GetDisplayVersion` |
| 0.2337 | main | `nn::fs::MountSaveData(name, uid)`: `fsp-srv` 51, the account save of the user; the host makes it the first time | `save: .../build/save/0400D4201C6EA000/account-<uid> open at commit 0` |
| 0.2363 | main | `nv::SetGraphicsAllocator`, `nv::InitializeGraphics`: the graphics start, below (phase 5a) | `nv: graphics allocator ... kept` |

Before phase 5a the boot stopped here, at 0.2393 s: `nv::InitializeGraphics` went on to
`nn::gs::sdk::BootGraphicsSystem` -> `nn::gsv::BootWithRemoteMemory` -> `nn::am::GetGraphicsSupervisor` (appletOE
`ISelfController` 2000), the graphics system the runtime does not emulate. Totals to that point (the `fnprof` run of
2026-12-07 00:48:11): 1,822 distinct guest functions entered, 418 of them in the NRO; 27 distinct SVCs; 65 distinct IPC
commands in 9 services; 25 threads created besides the main thread.

## Graphics and input

`nv::` and `nn::vi` are SDK overrides and the runtime is the NVN2 driver (`docs/dev/reference/vi.md`,
`nvn-objects.md`). Times from the run of 2026-12-07 02:51:54 (`avx2`, null back end, a capture of up to 600 frames);
the game's threads run in parallel here, so the rows of different threads interleave.

| Time | Thread | What happens | Log |
|---|---|---|---|
| 0.0644 | host | the NVN procedures: 381 the driver's own, 272 host, 73 traps; 12 SDK names overridden | `nvn: 726 procedures: ...` |
| 0.2313 | main | `nv::SetGraphicsAllocator` (kept), `nv::InitializeGraphics(NULL, 0)`: the remote-memory path, nothing booted | `nv: graphics system started (remote memory ...)` |
| 0.2315 | main | `nvnBootstrapLoader`, then 1,452 `nvnDeviceGetProcAddress` calls: the game asks for all 726 procedures; `nvnDeviceInitialize` (no debug layer); 92 `nvnDeviceGetInteger` | `nvn: device initialized, flags 0` |
| 0.2319 | main | `hid`: CreateAppletResource, the shared memory mapped (0x40000 bytes), ActivateNpadWithRevision, SetSupportedNpadStyleSet (0x1f), SetSupportedNpadIdType (5 ids): the Pro Controller connects to No1 | `hid: Pro Controller (script) connected to npad No1` |
| 0.2323 | the graphics thread | `nn::vi::CreateLayer` on the default display | `vi: layer 0 created on the default display` |
| 0.2324-0.2331 | main | `hid`: handheld activation mode, Joy-Con assignment Dual, six-axis sensor started, gyroscope drift mode, a vibration device list and its device, hold type, touch-screen resolution 1920x1080, ActivateTouchScreen | `ipc: first hid ... cmd 1004 SetTouchScreenResolution` |
| 0.2331 | the graphics thread | `nvnWindowInitialize`: 3 textures of 2560x1440, format RGBA8 sRGB (0x38), interval 1; `nvnQueueInitialize` (priority 100) | `nvn: window: 3 textures (3 active) of 2560x1440 format 0x38, interval 1` |
| 0.2333 | another | `hid` 214, vibration values (the Switch 2 form) | `ipc: first hid ... cmd 214` |
| 0.2333 | main | `nn::friends::Initialize`: `friend:u` CreateFriendService | `ipc: first friend:u ... cmd 0` |
| 0.2331-0.2350 | the graphics thread | 12 memory pools (3 sparse mappings into a virtual pool), 3 textures, a texture pool and a sampler pool, 13 syncs, 17 command buffers recorded and submitted (33 commands: texture pool, sampler pool, shader scratch memory); a `QueueWaitSync` on a sync not yet fenced; 9 fast-clear colours registered | `nvn: nvnQueueWaitSync: a queue waits for a sync not fenced yet` |
| 0.2404 | another | the RomFS archive's block index opened (957,777 records) | `zidx: ... 957777 records` |
| 0.2445 | a thread started at 0.2435 | `nn::audio::GetAudioRendererWorkBufferSize` -> `CreateAudioRendererManager(bool)` -> `CreateUserClientSessionByHipc`: `sm` GetServiceHandle `aud:u` | `sm: the game asked for service "aud:u", ...` |
| 0.2455 | | process exit 79 | `kernel: process exit 79: an unimplemented service was reached` |

At the stop (six runs of 2026-12-07 02:40 to 02:59): 35 host NVN procedures called, or 36 when the graphics thread
gets further before the audio thread ends the run (then 14 pools, 4 textures and one `nvnMemoryPoolGetBufferAddress`);
no trap; no shader loaded, no frame presented (the capture of the 02:51:54 run holds 17 submissions, 12 pools and 3
mappings, no present); 1 to 10 hid samples (one every 4 ms from the connection to the exit); process CPU 0.28 to
0.52 s, memory 460 to 505 MiB at the peak. 28 distinct SVCs and 80 distinct IPC commands (control requests and domain
closes included) were reached in the 02:51:54 run. The procedures and their calls are in `<log>-nvn.tsv`; what the
game asked of NVN is `docs/dev/game/rendering.md`.

## Phase 5a3: to the main menu

With `nn::codec`'s video decoders answered on the host (decision 0009, `docs/dev/reference/movies.md`) the game plays
its title movie and goes on. The run of 2026-12-07 06:18:24 (`avx2`, null graphics, no window, `--seconds 120
--audio null --audio-capture 10 --capture 600`, an empty `save-dir`, the route `routes/main-menu-new-save.txt`):

| Time | What happens | Log |
|---|---|---|
| 1.626 | `nn::codec::video::Initialize`; the movie player's VP9 decoder (work-buffer form, 2560x1440, output NV12) and three image pools of one image; libvpx on 4 threads | `video: VP9 decoder 1 (2560x1440) with libvpx on 4 threads` |
| 1.660 | the first picture read into the game's texture memory, inside an NVN memory pool | `video: first ReadDecoderOutputImageNv12`, `nvn: the host wrote 0x384000 bytes ... inside a memory pool` |
| 1.67 | the title movie's sound, a stream of its own (`snd/stream/song_movie_mtop_finalmix.dspadpcm.bfstm`), not the WebM's Vorbis (`movies.md#what-the-game-does`) | (`trace-ipc`) |
| 20.0 | the route presses A: the movie ends | |
| 21.07 | the title screen: the save's first file opened (`IFileSystem` 8), the user's profile and picture (`acc:u0` 5, `IProfile` 11 `LoadImage`); decoder 1 finalized at 21.14 after 1,037 pictures | `ipc: first nn::account::profile::IProfile cmd 11 LoadImage` |
| 30.0 | A on the title screen: with no save the game starts the beginner's tutorial (loading: CPU boost mode 2 at 30.36, back to 0 at 35.86) | `appletOE: CPU boost mode 2` |
| 34.96 | the tutorial asks the local date and time (`ITimeZoneService` 101) | `time: first ToCalendarTimeWithMyRule: ... (-03, UTC-10800 s, dst 0)` |
| 40-44 | PLUS, A at "Quer encerrar a sessão?" (end the session?), A past "Você pode rever..." (you can review it later): the tutorial is left | |
| 44.40 | the save is written: `CreateFile`, `SetSize`, `Write`, `Flush`, `Commit` (`save400.dat`), three commits | `save: ... committed (c1)` |
| 44.76 | the main menu (`layout/nxt/rm_main.narc`); its movie decoder (960x540) at 44.87 plays `mm_story.webm`, later `mm_swing.webm` | `video: VP9 decoder 2 (960x540)` |
| 74.85 | 30 s without input in the menu: `ISelfController` 62 `SetIdleTimeDetectionExtension(0)` | `appletOE: idle-time detection extension set` |
| 120.0 | `--seconds` reached: exit 0 | `kernel: process exit 0: --seconds reached` |

At exit: 7,159 frames presented in 120.00 s, 16.70 ms apart on average, 89.89 ms the longest, 2,551 presents more than
17 ms after the one before (call jitter: 16 display slots missed, `../reference/frame-pipeline.md#known-problems`); the presenting thread's CPU 1.49 ms a frame on average (31.25 ms at most); the process's CPU 106.61 s; memory
1,910 MiB (1,912 at the peak); 114 NVN host procedures called, 0 traps hit; 686 distinct shaders; 0 audio underruns
(`rendering.md`, `docs/dev/reference/movies.md#measurements`). The main menu alone, 50 to 120 s (`<log>-frames.tsv`):
4,200 frames, 60.00 a second, every one shown one 60 Hz period after the one before, presenting thread 1.63 ms of CPU
a frame. The title movie, 0 to 20 s: 1,173 frames (58.65 a second; 3 display slots more than a period apart); the
title screen and tutorial, 21 to 44 s: 1,370 (59.57 a second; 8). The `noavx2` build on the same route (06:46:17, same PC): the main menu's decoder at 44.86 s, 7,159 frames,
16.71 ms apart on average, 80.65 ms the longest, 2,814 presents over 17 ms after the one before; presenting thread
2.31 ms of CPU a frame (2.75 in the main menu, which shows 4,200 frames from 50 to 120 s, none late); process CPU
121.45 s; memory 1,911 MiB at the peak; 686 shaders; 0 underruns; exit 0 at 120 s.

Stops met on the way, each answered as the console does (`docs/dev/reference/services.md`):

1. 1.63 s, `nn::codec::video::Initialize` (the phase 5a2 stop, below): decision 0009.
2. 21.07 s, the save's `OpenFile`: the SDK's fs client refused it itself (2011-0141, the path's X buffer larger than the
   session's pointer buffer, which was 0), sent `IApplicationFunctions` 22 `SetTerminateResult` (not implemented then:
   exit 79) and would have aborted. `fsp-srv` now answers `QueryPointerBufferSize` 0x800, and 22 is answered.
3. 21.07 s, `IProfile` 11 `LoadImage` (and 10): the user's picture (`saves.md#the-users-profile-image`).
4. 34.96 s, `ITimeZoneService` 101 `ToCalendarTimeWithMyRule`: the PC's local time.
5. 74.85 s, `ISelfController` 62 `SetIdleTimeDetectionExtension`.
6. 36.04 s in one run of six through the tutorial: `nvnCommandBufferCallCommands: command handle ... is not a live
   recording` (exit 70), the runtime's own fault: a handle whose 16 control bytes filled a control chunk was retired
   when the game added the next chunk again (`frame-pipeline.md`; the test `gfx-nvn-submit`).

## Routes

Pad scripts (`input.md#pad-scripts`) that take the game to the main menu, timed with room for slower PCs. Measured
2026-12-07 (`avx2`, null graphics); the console's language Portuguese (Brazil), so the texts below are the game's
Portuguese. Each route's `Run:` line passes `--window-focus 0`: an automated run opens its window behind what the
PC's user works in, never taking the keyboard (`../reference/window.md#the-focus`). A run has no time limit of its
own (`../reference/build.md#the-watchdog`): add `--seconds N` (the route's end and a margin) or `--timeout N`, as
`tools/gfx/hw_measure.py` does.

`routes/main-menu-new-save.txt`, with an empty `save-dir` (no save): the main menu at 44.76 s.

| Time | Press | On screen |
|---|---|---|
| 20 | A | the title movie ends: the title screen |
| 30 | A | the title screen: with no save the beginner's tutorial starts (about 6 s of loading) |
| 40 | PLUS | the tutorial's menu: "Quer encerrar a sessão?" (end the session?) |
| 42 | A | OK |
| 44 | A | "Você pode rever..." (you can review it later) is closed: the save is written, the main menu opens |

`routes/main-menu.txt`, with a save that exists (made by the route above): A at 20 s and at 30 s, the main menu at
30.03 s.

`routes/main-menu-vk.txt` (phase 5c), with an empty `save-dir` and `--gpu vulkan`: the practice court's first frame
comes at about 38 s (frame 2118) and a PLUS at 40 s was not taken (run L74; why was not measured), so the PLUS is at
48 s; the main menu then shows five first-visit cards (GameShare, a new racket, "Cor nova! Luma", "Quadra nova! Quadra
galáxia", "Nova partida especial!"), each closed with A, and is clean from about 79 s (frame 4020). Under
`--vk-validation 1` the game runs about half as fast: `routes/main-menu-vk-validation.txt` puts the steps from the
PLUS 14 s later and 1.6 times further apart (run L91 reached the clean menu).

Routes of the hardware measurements and the flicker captures (2026-12-07, `--gpu vulkan`;
`../reference/memory-budget.md#how-to-measure`):

- `routes/practice-vk.txt`, an empty `save-dir`: the practice court and nothing more (it stays on the court);
- `routes/practice-pause-vk.txt`, an empty `save-dir`: the same with a PLUS at 48 s, which opens "Quer encerrar a
  sessão?" and leaves it open;
- `routes/tournament-vk.txt`, a save past the tutorial: RIGHT at 40 s (Aventura to Torneio), then A every 4 s from
  42 s to 82 s: Torneio, De simples, Copa Cogumelo, Mario, Raquete padrão, the bracket, the controls card, the
  match's introduction skipped; the first match (against Goomba, the stadium grass court) is on screen from about
  87 s (frame 5200) with Mario waiting to serve. A real match without the amiibo service that Free Play asks for;
- `routes/tournament-serve-vk.txt`: the same, then A at 100 s (toss) and at 100.8 s (hit): a rally follows;
- `routes/doubles-serve-vk.txt`, a save past the tutorial: Free Play doubles on the Academy hard court. Input ends
  before the first serve. Use the waiting players and the court lines to compare the two console profiles;
- `routes/adventure-story-vk.txt` (`hw_measure.py --route adventure`), a save past the tutorial: A at 46 s on
  Aventura (the file select), A at 55 s on "Novo jogo" of the first file; the story's opening movie (VP9 2560x1440)
  starts at once at about 56 s and stops at each caption until A shows the next one, 18 presses from 86 s to 356 s
  at the times of the session that built the route one look at a time (2026-12-08). It is the route of the owner's
  report that the story mode stalls (`../reference/movies.md#the-decoder`).

Routes of the settings menu (2026-12-08, `--gpu vulkan --gamepads 0`; `../reference/ui.md#how-to-test-it`, the results
in `../../tested/settings.md`): `routes/menu-match-vk.txt` (the menu over the match's introduction and over a rally,
the present mode, F11, the menu's language and size), `routes/menu-advanced-vk.txt` (the Advanced tab's live rows and Vibration
on the title screen, then the match), `routes/menu-restore-vk.txt` (Restore tab on two tabs), `routes/menu-restart-vk.txt`
(Language, then Restart now). Each file's head says how to run it.

Routes of the controller applet (2026-12-10, `--gpu vulkan --gamepads 0 --keyboard off`; the results in
`../../tested/README.md#the-controller-applet`): `routes/controller-applet-confirm-vk.txt`,
`routes/controller-applet-cancel-vk.txt` and `routes/controller-applet-close-vk.txt`, the tournament's first rally
with the controller gone at 104 s. The game asks for the applet about 5 s after a controller goes away in a match:
1 to 1 players in single mode, take over on, the supported styles 0x1f, no explain text (`nn::hid::ShowControllerSupport`
from the main thread).

Each step is a press of 0.15 s (`-` releases). nxnative's notes for this game give the same way (A through the movie
into the practice, then Plus to leave it), which this route measured again on this runtime
(`docs/research/nxnative-movies-and-cra.md`).

## The stop

Since phase 5a3 the route above meets no stop: the run ends at `--seconds`. The phase 5a2 stop, answered by decision
0009 (2026-12-07, `--timeout 60 --audio null`, 1.63 s from the start), was:

```
crash: host fault in guest code (on the console: a data abort) on thread 0x75 (core 2)
crash: lr 0x7000f479f4 (sdk+0x1479f4 _ZN2nn2os12SdkMutexType4LockEv+0x18)
crash: frame  0 0x70010e13c8 (sdk+0x2e13c8 _ZN2nn5codec5video6detail3ipc10InitializeEb+0x38)
crash: frame  1 0x70010e0b98 (sdk+0x2e0b98 _ZN2nn5codec5video6detail17ShimLibraryGlobal10InitializeEv+0x94)
crash: frame  2 0x70010de93c (sdk+0x2de93c _ZN2nn5codec5video10InitializeEv+0x2c)
crash: frame  3 0x70000887c0 (main+0x887c0)
crash: frame  4 0x7000088328 (main+0x88328 movie::VideoDecoder::Initialize(...)+0x80)
crash: frame  5 0x7002b13f74 (nro0+0xd13f74)
kernel: process exit 78: a memory fault
```

The game's movie player (`movie::VideoDecoder::Initialize` in `main`) has demuxed its first movie with the SDK's own
`nn::movie::MediaExtractor` (12 of its functions entered) and starts the hardware video decoder:
`nn::codec::video::Initialize` -> `ShimLibraryGlobal::Initialize` -> `detail::ipc::Initialize(bool)`, which locks the
mutex of `nn::gsv::GetUserSession()`, the session to the GraphicsSupervisor that `nn::gs::sdk::BootGraphicsSystem`
opens. Graphics are answered at NVN2 (`docs/decisions/0007-graphics-at-nvn2.md`) and the graphics system is never
booted, so the session is null and the lock reads address 0. What the next phase starts from:

- `main` imports the decoders of H.264, VP8, VP9 and AV1 (`nn::codec::Initialize*Decoder`, `Submit*InputBuffer`,
  `Acquire*OutputBuffer` with an `nn::gs::NativeSyncHandle`, `ReadDecoderOutputImageNv12/Rgba`, the decoder image
  pools) and AAC; which codec this movie uses is not read yet (the extractor's `GetTrackMimeType` answer).
- Where movies are answered is a decision (the next one, 0009): at `nn::codec`'s decoder API (a host decoder
  writing the image pool), or at the GraphicsSupervisor's video IPC below it. It is not taken here: making
  `nn::codec::video::Initialize` fail or skip would be an answer the console never gives.

Until the stop (`--timeout 60 --audio null --audio-capture 10 --capture 600 --fnprof 1`, the run of 04:37:22; the
log's `-frames.tsv`): 73 frames presented by 1.63 s (75 in an earlier run), the first at 0.40 s; display interval
17.13 ms on average, 2 of 72 a vsync late (33.33 ms); the presenting thread's CPU 0.87 ms a frame on average, 15.6 ms
at most; memory 649 MiB. 89 distinct shaders; 0 NVN traps hit, 95 host procedures called; audio renders from 0.27 s
(`audio.md`); `pl:u` gives font type 0 at 0.29 s; 5,870 functions entered.

Between the phase 5a stop and this one the game also asked, in order: `pl:u` 2010 and 2000 (`GetSharedFontLoadState`
-> `GetBuiltInFontData`, `docs/dev/reference/fonts.md`), `ICommonStateGetter` 61 and 60 (the default display
resolution and its event, from `nn::oe`), `ISelfController` 1 (`LockExit`, from
`nn::oe::EnterExitRequestHandlingSection`).

### The phase 5a stop: aud:u

```
sm: the game asked for service "aud:u", which the console has and this host does not implement yet
sm: caller: lr 0x7000f61e80 (sdk+0x161e80 _ZN2nn2sm16GetServiceHandleEPNS_3svc6HandleEPKcm+0x90)
sm: caller: frame  0 0x7000fd09c8 (sdk+0x1d09c8)
sm: caller: frame  1 0x7000fd08e8 (sdk+0x1d08e8 _ZN2nn5audio29CreateUserClientSessionByHipcEv+0xe8)
sm: caller: frame  2 0x7001004724 (sdk+0x204724 _ZN2nn5audio26CreateAudioRendererManagerEb+0x64)
sm: caller: frame  3 0x7001004820 (sdk+0x204820 _ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE+0x30)
sm: caller: frame  4 0x7001e36a8c (nro0+0x36a8c)
sm: caller: frame  5 0x7001e2c510 (nro0+0x2c510)
sm: caller: frame  6 0x70030507b0 (nro0+0x12507b0)
kernel: process exit 79: an unimplemented service was reached
```

The game sizes its audio renderer's work buffer; under it `CreateAudioRendererManager(bool)` opens a user session with
`aud:u` over HIPC (`CreateUserClientSessionByHipc`, the frames above). What the audio phase starts from:

- This SDK carries the renderer itself: 309 `nn::audio::server::` exports, 59 of `nn::audio::dsp::CommandListProcessor`,
  `nn::audio::ExecuteAudioRendererRendering` and `CreateAudioRendererManagerByDfc` (the SDK's exports, read with
  `recomp/nso.py`).
- nxnative's audio notes (facts): with a copy of `AudioRendererParameter` switched to rendering on the CPU and manual
  execution, the SDK's own renderer opens through `CreateAudioRendererManagerByDfc` with no IPC and is driven by
  `ExecuteAudioRendererRendering` from a guest thread; a renderer replaced that way still answers the size query with
  the service's work-buffer contract.

Either way (the service, or the SDK's own renderer on the CPU with a host audio output), it is the audio phase's work
and its decision; this phase stops at the first call it cannot answer faithfully. Phase 5a2 took the service, served
by the SDK's own server (`docs/decisions/0008-audio-boundary.md`).

Before the stop, of the graphics, audio and input libraries:

| Library | Entered | IPC commands |
|---|---|---|
| NVN (`nvn*`) | all 726 procedures asked for; 35 host procedures called (`docs/dev/game/rendering.md`) | none (the runtime is the driver) |
| `nv`, `vi` | `nv::SetGraphicsAllocator`, `InitializeGraphics` (SDK overrides); `nn::vi` Initialize, OpenDefaultDisplay, CreateLayer, GetNativeWindow (overrides) | none |
| `hid` | the SDK's npad, six-axis, vibration and touch-screen set-up | `hid` 0, 11, 66, 79, 100, 102, 109, 120, 124, 128, 203, 214, 1004; `IAppletResource` 0; `IActiveVibrationDeviceList` 0 |
| `friends` | `nn::friends::Initialize` | `friend:u` 0 |
| `audio` | `GetAudioRendererWorkBufferSize` | `sm` GetServiceHandle `aud:u` (the stop) |

## `main`'s imports entered

`main` imports 253 names, 250 of them defined by `sdk` (`Abort_()`, `_Z6Abort_v`, is defined by no startup module: the
NRO defines it, and it is bound lazily once the NRO is loaded); the boot enters 60 of them before the NRO.
In order of first entry, with the number of entries (from `--fnprof`; the counts of the lock functions move with
timing):

| # | Name | Entries |
|---|---|---|
| 1 | `memset` | 137 |
| 2 | `__cxa_guard_acquire` | 29 |
| 3 | `nn::os::SdkMutexType::Lock()` | 339 |
| 4 | `nn::os::SdkMutexType::Unlock()` | 400 |
| 5 | `nn::os::InitializeMutex(MutexType*, bool, int)` | 47 |
| 6 | `nn::os::LockMutex(MutexType*)` | 36 |
| 7 | `__cxa_guard_release` | 29 |
| 8 | `nn::os::UnlockMutex(MutexType*)` | 36 |
| 9 | `strlen` | 15 |
| 10 | `nn::oe::Initialize()` | 2 |
| 11 | `nn::os::GetSystemTick()` | 10 |
| 12 | `nn::os::InitializeEvent(EventType*, bool, EventClearMode)` | 3 |
| 13 | `nn::os::InitializeMultiWait(MultiWaitType*)` | 2 |
| 14 | `nn::os::InitializeMultiWaitHolder(MultiWaitHolderType*, EventType*)` | 1 |
| 15 | `nn::os::LinkMultiWaitHolder(MultiWaitType*, MultiWaitHolderType*)` | 2 |
| 16 | `nn::os::CreateThread(ThreadType*, void(*)(void*), void*, void*, unsigned long, int, int)` | 7 |
| 17 | `memcpy` | 19 |
| 18 | `nn::os::StartThread(ThreadType*)` | 7 |
| 19 | `nn::os::SignalEvent(EventType*)` | 1 |
| 20 | `nn::os::WaitAny(MultiWaitType*)` | 2 |
| 21 | `nn::diag::detail::NotNullImpl(unsigned long)` | 1 |
| 22 | `nn::oe::SetCpuBoostMode(CpuBoostMode)` | 1 |
| 23 | `nn::mem::StandardAllocator::StandardAllocator()` | 1 |
| 24 | `nn::mem::StandardAllocator::Initialize(void*, unsigned long, bool)` | 1 |
| 25 | `pthread_once` | 21 |
| 26 | `nn::os::SetMemoryAllocatorForThreadLocal(...)` | 1 |
| 27 | `__nnmusl_init_dso` | 2 |
| 28 | `nn::mem::StandardAllocator::Allocate(unsigned long, unsigned long)` | 42 |
| 29 | `memchr` | 25 |
| 30 | `pthread_mutex_unlock` | 128 |
| 31 | `nn::ro::ProtectRelro(...)` | 2 |
| 32 | `at_quick_exit` | 4 |
| 33 | `nn::mem::StandardAllocator::Free(void*)` | 26 |
| 34 | `pthread_mutex_lock` | 67 |
| 35 | `pthread_cond_broadcast` | 30 |
| 36 | `nn::os::InitializeSemaphore(SemaphoreType*, int, int)` | 1 |
| 37 | `nn::os::CreateSystemEvent(SystemEventType*, EventClearMode, bool)` | 2 |
| 38 | `nn::os::GetSystemTickFrequency()` | 1 |
| 39 | `nn::lmem::AllocateFromExpHeap(HeapHead*, unsigned long)` | 13 |
| 40 | `operator new(unsigned long)` | 7 |
| 41 | `nn::os::InitializeBarrier(BarrierType*, int)` | 2 |
| 42 | `nn::os::AwaitBarrier(BarrierType*)` | 12 |
| 43 | `nn::fs::SetAllocator(...)` | 1 |
| 44 | `nn::ro::Initialize()` | 1 |
| 45 | `nn::fs::QueryMountRomCacheSize(unsigned long*)` | 1 |
| 46 | `operator new[](unsigned long, std::nothrow_t const&)` | 1 |
| 47 | `sinf` | 20 |
| 48 | `std::string::push_back(char)` | 22 |
| 49 | `nn::fs::MountRom(char const*, void*, unsigned long)` | 1 |
| 50 | `nn::fs::OpenFile(FileHandle*, char const*, int)` | 1 |
| 51 | `strncmp` | 5 |
| 52 | `nn::fs::GetFileSize(long*, FileHandle)` | 1 |
| 53 | `nn::fs::ReadFile(unsigned long*, FileHandle, long, void*, unsigned long)` | 1 |
| 54 | `nn::fs::CloseFile(FileHandle)` | 1 |
| 55 | `nn::ro::RegisterModuleInfo(RegistrationInfo*, void const*)` | 1 |
| 56 | `nn::os::DestroyThread(ThreadType*)` | 6 |
| 57 | `operator delete(void*)` | 6 |
| 58 | `nn::os::FinalizeBarrier(BarrierType*)` | 2 |
| 59 | `nn::ro::GetBufferSize(unsigned long*, void const*)` | 1 |
| 60 | `nn::ro::LoadModule(Module*, void const*, void*, unsigned long, int)` | 1 |

Each of these runs as the SDK's own lifted code; none is replaced by host code (decision 0003). Their rows in
`docs/coverage.tsv` are `lifted`, with "entered Nx on the boot to the NRO capture" in the note.

## How to reproduce

```
uv run python tools/prepare/extract.py <the .nup or dump folder>   # once: build/game/1.1.1/exefs
uv run python tools/prepare/romfs.py                               # once: build/game/1.1.1/romfs
uv run python tools/build/build.py                                 # builds, captures the NRO, lifts it, builds again
build/bin/avx2/mtf-recomp.exe --timeout 20 --fnprof 1
```

Before phase 5a3 the run ended at the stop. Since then, to the main menu:

```
rm -rf build/save-route
build/bin/avx2/mtf-recomp.exe --seconds 120 --timeout 200 --audio null --save-dir build/save-route \
    --pad-script docs/dev/game/routes/main-menu-new-save.txt
```

The log and `<log>-calls.tsv` are in `build/logs/`; `docs/dev/setup.md` has the preparation steps in full.
