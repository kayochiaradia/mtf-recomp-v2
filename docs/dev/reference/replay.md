# Replaying a capture

## What it is

(Phase 5c.) `--replay FILE` plays a capture (`gfx-backend.md#capture-files`) through the Vulkan back end without the
game: the same submissions, presents and memory, in the file's order, so a picture can be reproduced, traced and
measured without running the game's CPU code (`runtime/gfx/replay/replay.c`).

## How it works

The replayer plays the front end's part. The memory pools are host memory it allocates at the capture's GPU addresses
(`gfx_gpu_to_host` answers through its table and the virtual pools' page tables); texture views, sampler states,
shaders and programs are the file's; each record goes to the back end in order. The game's syncs are not in a
capture: before guest memory changes (a MEMORY or HOSTWRITE record) after work was submitted, the replayer waits for
the GPU, so no submission reads bytes written after it (counted: "waits for the GPU before memory changed"). Shaders
are looked up by key as in a live run (`vk-shaders.md`); with a shader missing, `--vk-translate 2` translates it
before the draw so the picture does not depend on timing (the default, 1, skips its draws until it is ready).
`--frames N` stops after N presents. The end line gives frames, submissions, commands, memory records, waits and
time; the back end's own end lines follow.

Both the runtime and `tools/gfx/capture_read.py` accept a capture ending between records. They reject partial
headers, short records, truncated names or shader bytes, inconsistent command counts and mismatched memory or
texture write lengths. The replay checks these lengths before calling the back end for the record.

### The self-test

`gfx-replay-records` uses synthetic records and the null back end to check incomplete captures without a GPU.

`gfx-vk-replay` (`runtime/tests/test_vk.c`) writes a capture of its own (no game data: two small shaders compiled from
GLSL in the test's comment, a 64x64 picture) and replays it through Vulkan, then reads the results back:

- frame 1: clears, an indexed draw with 8-bit indices, a quad draw, a textured draw through the texture and sampler
  pools, a copy to a buffer, a counter report and an event, the screenshot;
- frames 2 and 3: what the GPU reads as the pools change between and within submissions: a uniform block the CPU
  rewrites before frame 3 (a mirror's page copy, or copy mode's upload) and one the GPU writes by a copy just before
  the draw that reads it (read where the GPU wrote it); the textured strip is an indirect draw, its record in pool A
  (`vk-backend.md#indirect-draws`); a strip whose fragment program reads its colour from bank 1, the shader's own
  constants, which the capture's SHADER record carries (cyan; black if they were lost on the way).

It runs in each pool mode (`--vk-pools`) and under `--vk-validation 1`, where it must report nothing. Skipped, with
the reason, on a PC without a usable Vulkan device.

## What the console does

Nothing: replays are a tool of this project.

## What we do the same and where we differ

- The waits before memory changes are stricter than the game's own syncs; a replay never runs ahead of its memory.
- A capture made by an older front end may not replay right: the 06:18 capture of 2026-12-07 replays its movie
  frames black (cause not determined); a capture made by the same build replays right.

### Measured

2026-12-07, RTX 5080, NVIDIA 621.47, i9-11900K, the tree of that date (no git). A 600-frame capture of the boot
(`--gpu null --capture 600`, 2.63 GB: the intro movie), replayed windowed (run P5): 600 frames in 10.33 s, 1,817
submissions, 318,854 commands, 2,481 MiB of memory records, 1,026 waits before memory changed; GPU work 0.42 ms a
frame (p99 0.53); 29 shaders, 19 pipelines (2.0 ms, cache warm); 4 mirrors (33.8 MiB). Frame 599 shows the intro movie
right (Mario serving). Under `--vk-validation 1` (P6) and with synchronization validation asked through
`VK_LAYER_VALIDATE_SYNC=1` (P8): 0 messages.

## Options

| Option | What it does |
|---|---|
| `--replay FILE` | replay this capture (with `--gpu vulkan` implied) |
| `--frames N` | stop after N frames |
| `--window`, `--shots`, `--vk-trace`, `--vk-pools`, `--vk-validation` | as in a live run |

## How to test it

`--selftest=gfx-vk-replay`; a capture of the boot replayed with `--shots 100,300,599` and compared with the live
run's frames.

## Known problems

- The old capture's black movie (above).
- A replay has no timing of the game: frame times measure the GPU and the back end only.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/replay/replay.c/.h` | the replayer |
| `runtime/gfx/backend/gfx_capture.c` | the capture decorator |
| `tools/gfx/capture_read.py` | the format's reader |
| `runtime/tests/test_vk.c` | `gfx-vk-replay` |
