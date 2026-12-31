# System design

How this project goes from the player's copy of Mario Tennis Fever to pixels and sound on a PC, and the rules that keep
its parts apart. This is the target design: a part not built yet is marked *(planned)*. `AGENTS.md` holds the working
rules; each folder's README names its files.

## 1. Goals, in order

1. **Fidelity.** Preserve game-visible behavior, graphics quality and the timing the game relies on
   (`docs/coverage.tsv`). Choose host scheduling, memory transfers and presentation for the PC. Check changes
   to these paths with correctness tests and frame timings from the same scene.
2. **Runs everywhere it can.** Windows and Linux; NVIDIA, AMD, Intel and integrated GPUs; the Steam Deck.
3. **Changeable.** A new upscaler, GPU quirk, game version or SDK service is a new file and a table row.
4. **Checkable without the game.** Most changes are proven in seconds by tests, captures and probes.
5. **Nothing of the game in the repository.** Everything derived from the player's copy lives in `build/` or in the
   installation folder. One exception, the owner's: the shipped pipeline list, shader hashes and draw-state numbers
   only (`docs/decisions/0015-shipped-pipeline-states.md`).

Not goals: emulating the CPU or the GPU below NVN2, reading encrypted formats, talking to Nintendo's online services.

## 2. The three stages

The separate Rust setup executable owns the wizard and headless preparation. Its embedded Python
runs the preparation steps. Both entry points produce the same marked installation. The launcher
starts the prepared game. See [the setup program](docs/dev/reference/setup-program.md).

```mermaid
flowchart LR
  subgraph SETUP["Setup: once per installation"]
    direction TB
    A["Game copy (.nup or folder)"] --> B["check + extract"]
    B --> C["lift main, sdk"] --> D["capture the game's NRO"] --> E["lift the NRO"] --> F["compile game library"]
    B --> G["extract shaders"] --> H["translate SM86 to SPIR-V"] --> I["shader pack"]
    B --> J["index the archive 42"]
  end
  subgraph BOOT["Boot: every launch"]
    direction TB
    L["claim guest address space"] --> M["load modules, bind imports"] --> N["start services"] --> O["run nnMain"]
  end
  subgraph RUN["Run"]
    direction TB
    P["guest code (generated C)"] <--> Q["host: kernel, SDK services"]
    P --> R["NVN2 front end"] --> S["render back end"] --> T["present chain"] --> U["screen"]
    Q --> V["audio, input, files, network"]
  end
  SETUP --> BOOT --> RUN
```

- **Setup** is a pipeline of steps, each a command with inputs, outputs and a key (a hash of its inputs and of the tool
  that runs it). A step whose key is unchanged is skipped; an interrupted setup resumes. Steps emit one JSON event per
  line, which every front end reads the same way: the setup window, RecompLauncher's headless mode, the CLI
  (`tools/setup/`, `docs/dev/reference/setup-steps.md`, `setup-events.md`). The NVN driver's tables come before the
  capture: the program writes them with its own probe.
- **Boot** is deterministic: the same installation boots the same way, and each stage logs what it decided.
- **Run** is the guest (the game's own code, as native C) and the host (everything the console provided).

## 3. Layers and who may depend on whom

```
app           the composition root: reads the configuration, wires the layers, starts the boot
ui            menus, setup window, start screen
gfx/vk        Vulkan back end, present chain, upscalers
gfx/nvn       NVN2 front end: objects, command logs, submit, sync
sdk  audio  input  net  video   the console's system services, answered at the IPC boundary; overrides by name where
              needed (video: nn::codec's decoders, decision 0009)
core          kernel (threads, cores, SVCs), memory, config, log, events, diagnostics
cpu           what generated C compiles against (registers, SIMD helpers, dispatch)
platform      Windows / Linux: threads, memory mapping, files, time, windows
```

A layer includes headers only from layers below it. The reverse direction goes through an interface the lower layer
owns (a table of functions the upper layer fills in at start) or through an event. A gate check of the include graph
that refuses cycles is *(planned)*.

The launcher (launcher/, Rust, decision 0014) is outside this stack: it starts the runtime as a program and links none of it. It has the same shape inside: a core with no operating system and a platform seam under it (section 4).

## 4. The seams (interfaces that isolate what varies)

| Seam | Interface | Implementations |
|---|---|---|
| Operating system | `platform.h` | `win32/`, `linux/` |
| Launcher's operating system | `Platform` (`launcher/core/src/platform.rs`: languages, CPU level, one-instance lock, the running game's window, run and watch the game, tell the player) | Windows (`launcher/app/src/windows/`), portable std-only (`launcher/app/src/portable.rs`), scripted (the tests) |
| Game copy | `GameSource` (list, read, size, hash) | `.nup` package, folder dump |
| Big archive `42` | `BlobReader` (read at offset) | plain file, zstd block index + side file |
| Module | `Module` (image, symbols, relocations, code ranges) | NSO, NRO |
| System service | IPC server: one handler per service command (`docs/decisions/0004`) | one file per service; the SDK's own lifted code is the client |
| SDK override | registry of `{symbol, fn, why, test}`, only where lifted code cannot run (hardware, NVN) | one file per area |
| Audio output | `AudioSink` (write frames, frames played, close): the ADSP paces itself on it | null, output device (WASAPI, PulseAudio), WAV capture (wraps another) |
| Video decoder | `VideoDecoderClass` (available + why not, open, send, receive, reset, close): one per `nn::codec` decoder, on a thread of its own | libvpx (VP9), scripted (tests) |
| Graphics back end | `GfxBackend` (submit, present, sync, map, read back, host writes) | Vulkan, null, capture (wraps another) |
| SM86 encoding | `EncodingSpec` (classes by opcode, bit slots, enums, tables: `sm86/decode/spec.py`) | the project's own table (`sm86/table/`, the one used); a developer's own specification, never fetched, for the checker only (decision 0010) |
| Translated shader | `<key>.spv` + `<key>.json`, keyed as the runtime keys a shader (`docs/dev/reference/sm86-interface.md`) | `sm86/pipeline.py` (decode, GLSL, SPIR-V, validation, needs) |
| GPU differences | `GpuCaps` (one table filled at device creation) | per vendor and driver, in one file |
| Temporal engine | `TemporalEngine` (available + why not, create, evaluate, destroy) | game's own, DLSS, FSR 3.1 or 4, XeSS |
| Frame generation | `FrameGenEngine` | built-in optical flow; DLSS FG and FSR FG *(planned)* |
| Controller | `PadDevice` (state, rumble, motion, identity) | SDL gamepad, keyboard, Steam Deck, scripted (tests) |
| Network transport | `LanTransport` (announce, scan, session) | UDP/TCP on the LAN, loopback (tests) |
| Setting | one declarative table (`runtime/core/base/cfg_table.toml`): key, type, values, default (the game's), live or restart, where shown; the owner module's applier, check and capability hooks | the runtime's C table, the player's docs and `recomplauncher.json` are generated from it; the menu reads it through `cfg_menu.h`; the player's values in `settings.toml` |
| Setup step | `Step` (`tools/setup/step.py`: inputs, key, outputs present, run, cleanup; a new step is a file and a row of `registry.py`) | environment, check, extract, romfs, lift, link, nvn, capture, lift-nro, link-nro, shader-extract, shader-translate, shader-pack, finish (`docs/dev/reference/setup-steps.md`); their events, codes and front ends: `setup-events.md` |

Every engine and device reports *why* it is unavailable in words the menu can show. Nothing is silently replaced: a
saved choice that cannot run here stays saved and its row says why.

## 5. Guest and host

- **Addresses.** Guest address equals host address. `recomp/layout.py` is the only place that decides module bases
  (`main`, `sdk`, a reserved slot for the NRO), all below 2^39. The memory regions the game's NPDM and allocator ask for
  (heap, alias, stack, system resource) are reservations committed on demand.
- **Calls.** A direct call is a C call; an indirect call goes through one dispatch table. The SDK's own lifted code runs wherever it can
  and reaches the host through SVCs and IPC, as on the console; a name with a registered override binds to it. A name
  nothing defines binds, as the console's lazy binding does, to a trap that names the symbol if it is ever called:
  never a silent stub.
- **Threads.** One host thread per guest thread, six virtual cores as on the console, a core held only while guest
  code runs. Host waits use per-owner mutex lists and separate tables for conditions and address waits.
  The game sees priority, arrival order, wake results and deadlines. Long work (shader translation, pipeline
  builds, file reads, decoding) runs on worker threads that hold no virtual core.
- **The system process.** Console server code the SDK carries (the audio renderer's server, `docs/decisions/0008`)
  runs lifted on threads of a second process the kernel knows, on the two cores the application lacks, so what
  separates processes on the console (handles, transfer memory, who may map what) holds. It shares the host process,
  and through the SDK's code the game's `nn::os` and heap state (`docs/dev/reference/threads.md#the-system-process`).
- **The NRO.** `main` is a loader that unpacks the game. Setup runs it once in a restricted boot (measured: about 0.2 s) (no window, no audio)
  until it hands the NRO to `nn::ro`, checks the NRO's SHA-256 against the NRR, and lifts it. At run time `nn::ro`
  maps the already lifted module at its reserved base.

## 6. The frame

```mermaid
flowchart LR
  G["game thread: nvn calls"] --> L["command log"] --> S["submit: resolve, order, enqueue"]
  S --> RQ["replay queue"] --> RP["replay: log to Vulkan, in parts"] --> GPU[("GPU")] --> C["completion: write-back, fence"]
  C -. fence .-> G
  RQ --> P["present"] --> TC["temporal chain"] --> FG["frame generation"] --> O["output: scale, HDR, UI"] --> SC["screen"]
```

- The game's thread only records and enqueues. Replay, GPU submission, completion and present each have a thread and a
  queue between them; the only places one waits for another are listed in `runtime/gfx/README.md` with the reason.
- Data that crosses from the game to the replay is snapshotted or owned by the receiver from the submit on: the README
  of each queue says who owns what and until when.
- The **present chain** is a fixed sequence of stages with one input and one output each (scene, temporal engine,
  frame generation, scale and tone map, UI). Each stage is replaceable and can be bypassed; "Game's own" is the chain
  with every optional stage bypassed.
- As built in phase 5c (`docs/dev/reference/vk-backend.md`, `vk-memory.md`, `vk-present.md`): a submission's records
  are copied into its job at the submit, but the game's memory pools are not snapshotted there. The GPU reads them in
  place (imported host memory: integrated GPUs), from device-local mirrors brought up to date with the pages the CPU
  wrote at the start of each job (discrete GPUs: a job sees the CPU's writes made before it starts, which can be later
  than its submit), or from device copies uploaded at each job's start and written back after it (a driver without
  host import). Reading imported memory in place over PCIe cost a discrete GPU about 20 ms a frame on the practice
  court; mirrors bring it to about 2 ms.
- The chain above is only partly built as one: the upscalers run on each 3D view during the replay
  (`docs/dev/reference/vk-backend.md#the-upscaler-row`), frame generation runs at the present
  (`docs/dev/reference/vk-framegen.md`), and there is no HDR output.

## 7. Configuration

Precedence, highest first: command line, environment variable, the player's `settings.toml`, a device profile
(Steam Deck, when one exists), the table's default. The default is always what the console does. A setting is either
live or applies after a restart, and the table says which: live only when its module registers an applier. Unknown
keys are kept and warned about; bad values warn and fall back to the default (decision 0013,
`docs/dev/reference/settings.md`).

## 8. Failure handling

| Failure | Behaviour |
|---|---|
| Wrong or damaged game copy | setup stops at `check` with what was found and what is expected |
| Setup interrupted | finished steps keep their keys; the next run goes on |
| Missing optional library (DLSS, FSR, XeSS) | the engine reports why; the game's own path runs |
| Shader with no translation | the draw is skipped, logged once with the shader's key, counted in the run report |
| Vulkan device lost | breadcrumbs name the last pass and shader; one automatic device rebuild, then a clear error |
| GPU out of memory | eviction by a stated order, then lower-cost paths, then an error that names the limit |
| Guest crash | a report with guest registers, module-relative addresses and the last service calls |
| Save write | written to a temporary file and renamed; a failed write never replaces a good save |

A fatal error says what happened, where the log is, and what the player can do.

Phase 5c differs on two rows: a lost Vulkan device is reported (the driver's fault addresses and dump, the job and
programs with `--vk-serial`) and ends the run, with no device rebuild; GPU memory is not evicted: mirrors stop at
half the largest device-local heap and further pools are read in place.

## 9. Observability

One log per run with a fixed prefix per subsystem; a per-frame table (CPU and GPU time per stage) on request; counters
of every SDK call by name (which feed the coverage report: called and never tested); a flight recorder kept in memory
and written on a crash. Diagnostics are off the frame's critical path unless switched on.

## 10. Testing

| Level | What | Needs the game |
|---|---|---|
| Unit | Python tools, pure C units, each registered SDK function against its documented behaviour | no |
| Differential | lifted instructions against a reference CPU emulator | no |
| Probes | runtime pieces in isolation (`--selftest`, `--probe-*`) | no |
| Capture replay | a recorded frame stream replayed through the back end, image by image | a capture, made once |
| GPU matrix | probes and replays on every GPU of the machine and on a software Vulkan | no |
| Scripted play | input scripts from boot to a match, with checkpoints and screenshots | yes |

The gate (`tools/gate.py`) runs the levels that need no game on each change, on the machine's own GPU. A matrix over
several GPUs is *(planned)*; scripted play is run by hand, not by the gate.

## 11. Folders on the player's PC

```
<install>/
  MTF Recomp.exe            the launcher, what the player opens (Windows)
  mtf-recomp(.exe)          the game's program, linked on the player's PC by the setup steps from the runtime kit;
                            mtf-recomp-install.txt beside it marks the installation
  kit/                      the runtime kit the program is linked from (the runtime as a static library)
  fonts/                    the project's own font set and its licences (decision 0011), shipped with the runtime
  game/                     everything made from the player's copy
    exefs/                  extracted modules
    nro/  nvn/              the captured NRO; the NVN driver's tables (the program's probe)
    code/                   generated C and objects, only while the setup steps run
    shaders/                the shader pack; cache/ the driver's pipeline cache (per GPU and driver), dump/ shaders
                            the pack lacked (--shader-dump)
    captures/               graphics captures (--capture), which hold the game's data
    romfs/                  the archive's index and side file (the .nup is read in place)
    setup-state.json        the steps' keys and records
    ready.json              written last by the setup steps: the game is prepared
  save/  config/  logs/     the player's data; never touched by an update or a rebuild
  screenshots/  amiibo/     the player's own files
```

An update replaces the runtime and reruns only the steps whose keys changed. Removing `game/` and the program (which
holds the game's code, compiled) returns the folder to a state that holds nothing of the game.

The runtime knows an installation by its own marker beside the program (`mtf-recomp-install.txt`), never by
`ARCHITECTURE.md`, which marks a checkout. Everything it writes goes under the installation, or, when the
RecompLauncher sets `RECOMPLAUNCHER_DATA`, under that folder with the same sub-layout (`game/`, `save/`, `config/`,
`logs/`); what it only reads (`fonts/`, the pipeline list, the DLLs) stays beside the program. An installation plays
on Vulkan and never starts the shader translator. An explicit option wins over all of it; a data folder that cannot be
written stops the start with exit code 5 and what to do. Owner page: `docs/dev/reference/install-folders.md`.

The game's program is linked on the player's PC from the runtime as a static library (the runtime kit,
`build/lib/<target>-avx2/`), the game's generated C and the game glue: `docs/dev/reference/build.md`. The project
builds one CPU level, x86-64-v3 (decision 0016).

## 12. Decisions on record

Each decision that shapes the system gets a short note in `docs/decisions/NNNN-title.md`: the question, the options
weighed, the choice and what would make us revisit it. Written so far: 0001 to 0019, listed in
`docs/decisions/README.md` (0013 the settings table as data; 0014 the launcher in Rust: `build/MTF Recomp.exe`; 0008
the audio boundary: the SDK's own renderer server answers `aud:u`, the ADSP is replaced at `nn::audio::dsp`; 0009
movies: `nn::codec`'s video API answered by name with a host decoder, libvpx; 0010 the SM86 encoding specification is
never fetched or shipped: until the project's own table exists, the setup's "translate SM86 to SPIR-V" step runs only
on a developer's machine, which the project's own table, `sm86/table/`, has since replaced; 0016 one CPU level;
0017 to 0019 the setup and launcher windows).
Without a note of their own: the base on mkw-recomp's design and decrypted input only.
