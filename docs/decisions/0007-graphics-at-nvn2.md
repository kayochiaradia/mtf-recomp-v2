# 0007. Graphics are replaced at the NVN2 API; the graphics system and the display below it are not emulated

Status: accepted (phase 5a, 2026-12-07). Matches `ARCHITECTURE.md` (section 1, "Not goals: emulating the CPU or the
GPU below NVN2"; section 4, "SDK override ... only where lifted code cannot run (hardware, NVN)").

## Question

On a Switch 2 the game draws through NVN2. The NVN2 driver is not a system module: it is compiled into the game's own
`sdk` module (726 procedures, found by `tools/survey/nvn_driver.py`), and the game reaches every procedure through
`nvnBootstrapLoader` and `nvnDeviceGetProcAddress`, which look the name up in the driver's sorted table. Below the
driver, the console boots its graphics system (`nv::InitializeGraphics` -> `nn::gs::sdk::BootGraphicsSystem` ->
`nn::gsv::BootWithRemoteMemory`, a session to the GraphicsSupervisor through appletOE `ISelfController` 2000), talks
to the GPU through `nvsrv`, and shows frames through `nn::vi` layers and their native windows. Where does the PC
answer?

## Options weighed

1. **Below the driver.** Run the lifted driver and emulate what it talks to: the GraphicsSupervisor and `nvsrv`
   services, the GPU's command processor (the methods the driver writes into command memory), its memory manager and
   the display. This is a GPU emulator (the approach of console emulators).
2. **At the NVN2 API (mkw-recomp's approach).** The runtime is the driver: `nvnBootstrapLoader` is an SDK override,
   and the address it hands out for each name is a host function (H) of a front end that keeps NVN objects and records
   commands, or a trap (T) that ends the run naming the procedure. Below it nothing is emulated: `nv::` and `nn::vi`,
   which only feed the driver, are SDK overrides too.
3. **Above NVN** (the engine's renderer). Game-specific and unfaithful by construction; rejected without measurement.

## Choice

Option 2, with one refinement of mkw-recomp's version: procedures of plain-data objects (builders, state objects,
texture views, buffers, events, samplers) whose driver code is pure (no call, no global data, no system register, or
run in Unicorn on its arguments only) are handed out as **the driver's own lifted code** (kind D, 381 of 726), so their
bytes are the console's without a host copy of each layout. Reasons:

- **Fidelity where it is observable.** What the game reads back from NVN (object layouts it inspects, sizes and
  alignments, device information, report values, syncs, the window's pacing) is either the driver's own code (D) or
  host code written against the driver's layouts and checked by self-tests. What option 1 would add (the GPU's
  methods) the game never reads.
- **Size.** The boot asks for all 726 procedures (1,452 calls of `nvnDeviceGetProcAddress`) and calls 35 host procedures before the stop at
  `aud:u`; 73 procedures (ray tracing, DLSS, mesh shaders, device commands, GL interop) are traps. Option 1 would need
  the GSV, `nvsrv` and an Ampere command processor before the first frame.
- **`nv::` and `nn::vi` have no reader on the PC.** The graphics system is booted for the driver, and the native window
  of a `vi` layer is read only by `nvnWindowBuilderSetNativeWindow`. With the driver on the host, answering their IPC
  (GSV, `vi:u`, the binder of the native window) would emulate a display stack nothing reads. They are replaced by
  name (`runtime/sdk/override/`), each entry with its reason and self-test (decision 0003 allows this "only where lifted
  code cannot run").
- **A trap is not a stub.** A procedure not implemented stops the run with its name and caller; no T procedure was
  called in the boot.

## Measured

- The driver's table: 726 names, sorted, with a parallel table of relocated function pointers; 452 pure accessors,
  5 more checked by running them in Unicorn (`tools/survey/nvn_driver.py`, `build/game/1.1.1/nvn/procs.tsv`).
- `nvnDeviceGetInteger`: 180 items; 163 are driver constants, 17 read the device object (filled from the GPU at run
  time on the console): those keep NVN1's values (`docs/dev/reference/nvn-objects.md#device-information`).
- The boot with the null back end (`docs/dev/game/boot.md`): device, 12 memory pools (3 sparse mappings), 3 textures,
  a texture pool and a sampler pool, a window of 3 textures of 2560x1440 RGBA8 sRGB at interval 1, a queue, 17 command
  buffers submitted (33 commands), 13 syncs; then the run stops at the audio service, before the first present.

## Revisit if

- the game reads driver state that the front end does not write (a field of a host object read by inlined SDK code or
  by a D procedure): each such field is listed in `nvn_obj.h` and checked by `tools/survey/nvn_driver.py`;
- a D procedure turns out to read a host object's private state (the survey's run checks list what each may read);
- the game uses the native window or the GraphicsSupervisor for something other than the driver.

## Follow-up (2026-12-11, installer stage I2): the tables without Unicorn

A player's preparation cannot run the Unicorn survey (no Python packages, no emulator), so the game program writes the
driver's tables itself: `mtf-recomp --nvn-probe` boots the modules without the NVN front end and runs the driver's
lifted code under watched pages instead of an emulator's hooks. Its two files are the survey's byte for byte on the
1.1.1 copy; the survey stays the developer's cross-check, compared by the gate (`tools/survey/nvn_probe_check.py`).
Nothing above changes: the same table, purity, run checks and device answers. Reference:
`../dev/reference/nvn-objects.md#the-probe`.

Code: `runtime/gfx/nvn/`, `runtime/sdk/override/`, `tools/survey/nvn_driver.py`, `tools/survey/nvn_names.py`.
Reference: `docs/dev/reference/nvn-objects.md`, `frame-pipeline.md`, `gfx-backend.md`, `vi.md`.
