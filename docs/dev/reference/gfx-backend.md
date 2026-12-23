# Graphics back ends

## What it is

What executes the work the NVN2 front end records: the interface `GfxBackend` (`runtime/gfx/nvn/gfx_backend.h`), the
null back end (no GPU), and the capture decorator, which writes everything it is handed to a file and forwards it to
another back end. The Vulkan back end (phase 5c) is a page of its own (`vk-backend.md`); a capture can be played
through it without the game (`replay.md`). `tools/gfx/capture_read.py` reads capture files.

## How it works

### The interface

The front end owns every NVN object and calls a back end only with plain data: memory pools by serial and GPU address
(`pool`, alive or finalized), sparse mappings (`map`: a virtual pool's range now shows a physical pool's bytes, or
nothing), interned texture views and sampler states (`texview`, `sampler`, each once), shaders and programs (`shader`
once per distinct shader, `program` with its stage mask and shader ids), resolved command streams (`submit`; a back end
may keep a stream's bytes instead of copying them, `frame-pipeline.md#the-copies-of-a-recording`), fences
(`fence` returns the value of everything submitted so far, `completed`, `wait`), presents (`present`: the window, the
frame, the texture view, the crop, the interval, the display slot), CPU texel access (`read_texels`, `write_texels`),
host writes (`host_write`, phase 5a3: the host itself wrote a range of an NVN memory pool, outside NVN; the back end
refreshes whatever copy of those bytes it keeps) and `finish` at exit. One call is optional (NULL in a back end that
does not use it): `texture_registered`, at every `nvnTexturePoolRegisterTexture` with the interned view (any guest
thread; `texview` said the id first), which the Vulkan back end uses to prepare textures before their first draw
(`vk-formats.md#prepared-ahead`); the capture back end forwards it and records nothing (a capture's replay has no
registrations). The Vulkan back end adds no other call: what it needs beyond these (which pages the CPU wrote, for its
device copies of pools) comes from the host's write tracking (`memory.md#write-tracking`).

Host writes come from the movie decoders (`movies.md#image-pools`): each picture the game reads with
`ReadDecoderOutputImageNv12` lands in its own texture memory inside an NVN pool, written by the host, not by the game's
CPU code or a GPU command. The composition root points the video area's write hook at `nvn_host_wrote`
(`nvn_pool.c`), which hands a range inside a pool to the back end (on the caller's thread, no front-end lock held) and
counts the ones outside any pool (the decoder's own image pools); the exit report gives both counts. One back end is active, chosen by the composition root before the boot (`--gpu`); calls come
from guest threads, with the front end's work lock held for submit, fence and present, so they arrive in submission
order. A back end reads guest memory through `gfx_gpu_to_host` (the front end's pool table, sparse pages included).
A contiguous read can end at a 64 KiB page boundary. For multi-page textures `gfx_gpu_virtual_bytes`
gives the length remaining in that pool even when the first page is absent. The replayer implements
the same two queries. See [virtual textures](vk-formats.md#virtual-textures).

### The null back end

`runtime/gfx/backend/gfx_null.c`. Every submission completes at once and advances the fence. Of what a GPU would do,
only the effects the CPU can see in memory are carried out, in stream order: event signals, counter reports (the
timestamp in the front end's clock, every other counter 0), value reports, buffer copies, buffer fills and
uniform-buffer updates. The GPU's writes land in the game's memory, CPU-visible pool or not, as on the console. Draws,
dispatches, clears and texture copies produce nothing; texel reads give zeros; a host write needs nothing (it keeps no
copy of guest memory). At exit it logs its submissions, records and presents.

### What the null back end changes

For the game, against a console:

- Render targets and textures the GPU would write keep their old bytes; a texel read returns zeros. Anything the game
  reads back from rendering (screenshots, picking by colour, luminance histograms for exposure, GPU-computed results
  in buffers written by compute shaders or transform feedback) is not what the console gives.
- Counter reports other than timestamps (samples passed, primitives generated...) are 0: an occlusion query says
  "not visible".
- GPU time is zero: timestamps around GPU work differ by nothing but host time between submissions; a game that
  scales work by measured GPU time would see an idle GPU.
- Syncs, events and value reports behave as on a GPU that is infinitely fast: every wait for the GPU returns at once.
  The pacing that remains is the window's 60 Hz clock (`frame-pipeline.md#presenting`).

None of this changes the game's CPU-side logic until it reads something the GPU wrote. The boot reached so far
(`docs/dev/game/boot.md`) submits 33 commands, all state (texture pool, sampler pool, shader scratch memory), and no
draw.

### Capture files

`--capture N` wraps the chosen back end in the capture decorator (`runtime/gfx/backend/gfx_capture.c`), which writes
`<capture-dir>/<run>.nvncap` until N frames were presented (or the run ends), then forwards everything. The file is
what a back end needs to run the frames again without the game:

```
"NVNCAP01", u32 version 3 (1: before the DEVICE record; 2: before a shader's own constants), u32 0, then records
{u32 type, u32 size, size bytes}, little endian
 1 NAMES    every command procedure's id, name and signature (first)
 2 POOL     pool serial, GPU address, size, flags, alive
 3 TEXVIEW  an interned texture view: description, view, layout, GPU address and sizes
 4 SAMPLER  an interned sampler state (40 bytes)
 5 SHADER   id, stage, control section and code sizes, SHA-256 key, control section, code, then (version 3) the
            shader's own constants (bank 1), the rest of the record
 6 PROGRAM  serial, stage mask, alive, 8 shader ids
 7 SUBMIT   queue serial, command count, the resolved records
 8 PRESENT  window serial, frame, texture view, crop, interval, display time
 9 MEMORY   GPU address, size, the guest bytes a following submission reads
10 TEXELS   texture view, write, region, strides, texels (writes only)
11 END      frames written
12 MAP      virtual pool serial, GPU address, physical pool serial (0: unmapped), physical offset, size
13 HOSTWRITE GPU address, size: the host wrote this range of a pool (phase 5a3), followed by MEMORY records of its
            changed pages, so a replay has the picture before the submission that samples it
14 DEVICE   (phase 5c, version 2) u32 flags, i32 depth mode, i32 window origin mode: the device as the game set it
            (written at the start and again when it changes), so a replay draws with the same origin and depth range
```

Guest memory is written by 4 KiB page before the submission that reads it, and again only when its bytes changed
since they were last written (a hash per page): the vertex, index, uniform, storage and indirect buffers a submission
binds or names, the source of buffer copies, the descriptors its texture handles name, and the storage of each texture
a descriptor names, once, at its first use. A range over 64 MiB is cut and counted. When a pool is finalized, its
pages and the storage of the texture views in it are written again at their next use even if their bytes hash the
same: a new pool may take the same addresses (the game's heap; the GPU window's ranges, `nvn-objects.md#the-gpu-window`)
and the replay gives it new memory, zeros until written. The exact field layout is in the reader's docstring
(`tools/gfx/capture_read.py`), which is the format's second, independent implementation:

```
uv run python tools/gfx/capture_read.py build/captures/<run>.nvncap [--frames N] [--commands N] [--json]
```

prints the frames, submissions, commands, guest memory, objects and shaders by stage, then one line per frame (its
submissions, commands, memory, the presented view and interval, the most frequent commands). The captures hold the
game's data: they stay under `build/`.

## What the console does

The GPU runs the work; nothing is recorded.

## What we do the same and where we differ

- Same (null): every CPU-visible effect of the work, in stream order; sync and event semantics.
- Different (null): no images, zero counters, zero GPU time (listed above).
- Vulkan: images; counters other than timestamps read 0 (`vk-backend.md#known-problems`).

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `gpu` | `MTF_GPU` | `null` | the back end: `null`, or `vulkan` (`vk-backend.md`; its options are there) |
| `capture` | `MTF_CAPTURE` | 0 | write the graphics work of the first N presented frames to `<capture-dir>/<run>.nvncap`; 0: off |
| `capture-dir` | `MTF_CAPTURE_DIR` | `build/captures` | folder of the captures |

## How to test it

- The `gfx-capture` self-test in `runtime/tests/test_gfx.c` reads back two captured frames. It checks that the names
  come first and a virtual page maps to the second physical page, then the first, then no page. The refused
  request contributes no record. It also checks the pools, three shaders, four programs, one submission, the
  memory the copy read, the two presents and the END record.
- Self-test `gfx-nvn-submit`: the null back end's value report and buffer copy (`frame-pipeline.md#how-to-test-it`).
- Self-test `gfx-nvn-pools`: `nvn_host_wrote` inside a pool reaches the back end, outside one is only counted;
  `gfx-capture` reads the HOSTWRITE record back. `video-pools` checks the addresses and sizes the video area reports.
- `tests/test_gfx_tools.py`: the reader on files written record by record (every type, a file with no END record, a
  cut file, malformed submissions and records).

## Known problems

- Texture storage is captured once, at its first use: what the game's CPU code rewrites in place later, outside NVN,
  is not seen. What the host writes (decoded movie pictures) is: HOSTWRITE records (measured: 924 in the 600 frames of
  the title movie, `boot-20261207-061824-avx2-23516.nvncap`).
- A capture made by an older front end may not replay right (the 06:18 capture of 2026-12-07 replays its movie
  black; `replay.md`): replay captures made by the same build.

## Code files

`runtime/gfx/nvn/gfx_backend.h`, `nvn_backend.c`; `runtime/gfx/backend/gfx_backends.h`, `gfx_null.c`, `gfx_capture.c`;
`runtime/app/main.c` (`choose_gpu`); `tools/gfx/capture_read.py`; `runtime/tests/test_gfx.c`; `tests/test_gfx_tools.py`.
