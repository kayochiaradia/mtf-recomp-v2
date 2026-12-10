# The frame pipeline

## What it is

How the game's GPU work goes from NVN calls to a back end and to the display: recorded commands, command buffers and
handles, queues, syncs, the window's present pacing, and how a run is measured. The objects themselves are
`nvn-objects.md`; the back ends are `gfx-backend.md`.

## How it works

### Recorded commands

A command is one record (`nvn_cmd.h`): an 8-byte head `{procedure id, size in 8-byte words with the head, flags}` and
the procedure's arguments as words. Each of the 128 command procedures has a signature in `nvn_cmd_sig.inc`, one
letter per argument after the command buffer, and one routine (`nvn_cmdrec.c`) records any command from its guest call
and decodes any record:

| Letter | Argument | Recorded as |
|---|---|---|
| `i u z I` | int32, uint32, boolean, 64-bit value (address, size, handle) | one word |
| `f` | float | one word (its bits) |
| `T`, `t` | a texture and its view, a texture | the interned texture view's id (`nvn-objects.md#descriptors`) |
| `R` | SetRenderTargets' colors, views, depth, depth view | count + 1 interned views |
| `p s` | program, sync | the object's serial |
| `e` | event | its GPU address and the host address of its value |
| `P Q` | texture pool, sampler pool | the descriptors' GPU address and count |
| `m` | memory pool | its GPU address |
| `bN` | pointer to N bytes | the bytes, word-padded |
| `aN` | array of N-byte elements (count: the previous argument) | the elements |
| `dN` | as `aN`, read when submitted (the Deferred procedures) | the guest pointer; the submitted copy holds the elements |
| `c` | string | its length, then its bytes |

A back end reads a record through `nvn_cmd_decode`; it never sees a guest object. The capture file carries the names
and signatures, so a reader needs no copy of the table (`gfx-backend.md#capture-files`).

### Command buffers

On the console the driver writes GPU methods into the command memory the game adds, keeps what a handle needs in the
control memory, and calls the game's memory callback when either runs out (`nvn_cmdbuf.c`). Here commands are recorded
in host memory, never in the game's; the game's memory is accounted as if they were written there (each record's size
as command bytes; 16 control bytes per handle and per called handle), so the callback comes when the console's would,
give or take the record sizes. `GetCommandMemoryUsed`, `GetControlMemoryUsed` and the free-space getters answer from
that accounting. `EndRecording` returns a handle: the host address of the finished recording. It lives until the game
adds again the control memory that holds the handle's own 16 control bytes (the console's own lifetime); an unknown
handle is fatal, and the message says whether and when it was retired (the last 1,024 retired handles are kept, with
the control memory added over them). Since phase 5a3 a handle remembers where its 16 bytes start: when they filled a
control chunk exactly, the cursor after them is the next chunk's first byte, and the game adding that next chunk again
retired a handle still in use (`docs/dev/symptoms.md`).
`CallCommands` and `CopyCommands` inline the called recordings.
The live recordings are found two ways, under one lock: by handle (an open-addressed table) and by the 4 KiB page of
their control bytes (65,536 buckets), so that control memory added again retires only the recordings inside it. The
game records from six worker threads at once and adds control memory about 90,000 times in the tournament route;
walking the whole handle table on each of those, under the lock, made the workers queue behind each other at the
match's intro cuts (measured with the sampling profiler, `profiler.md`; `docs/dev/symptoms.md`).

### Queues

`nvnQueueSubmitCommands` resolves each handle (deferred arrays read now) into one stream and hands it to the back end
at once, in order, under one lock (`nvn_queue.c`, `nvn_work.h`); then the syncs the stream fences get the back end's
value. `Flush` has nothing left to send. `Finish` waits until the back end completes everything submitted. The queue's
own memory (its size from the driver's `nvnQueueBuilderGetQueueMemorySize`) is the game's and stays unused.

### Syncs

A fenced sync holds the back end's value for everything submitted up to and including its submission: one timeline for
all queues (`nvn_sync.c`). `nvnSyncWait` returns at once when that value is complete, TIMEOUT_EXPIRED for a zero
timeout or at the timeout, and gives its virtual core up while it waits. A wait on a sync never fenced waits for another
thread to fence it, as the console would. `nvnQueueWaitSync` (a GPU-side wait) passes a sync already fenced; one fenced
later by another queue is not waited for (noted at the first sight: "Known problems").

### Presenting

The window's textures go round between the game and the display (`nvn_window.c`). The driver's window fields are
written as the driver does: native window +8, crop +0x10, texture count +0x20 (at most 4), active count +0x24, present
interval +0x28, HDR metadata +0x38, textures +0x68; its getters, `SetCrop` and `SetNumActiveTextures` run the driver's
own code on them.

The display is a host clock at 60 Hz (`#pacing`). A texture comes back to the game when the next present replaces it
on screen: `AcquireTexture` hands textures out in turn and sleeps until the one it hands out is back (giving its core
up), then fences the sync it was given. Acquiring a texture still on screen with no other present to come is fatal
(the console's acquire would never return). After each present the composition root's hook runs (the run's bounds and
frame log).

### Pacing

The display is a host clock at 60 Hz (`nvn_pace.c` `nvn_pace_slot`). A present takes a slot one period times the
interval after the previous slot; interval 0 shows at once; a present late by a period or more starts a new phase at
its own time. A present late by less than a period follows `late-frame`:

- `now` (the default): it is shown at once and the phase is kept: the next present's slot is still one period after
  the slot it missed. On the monitor that picture follows the one before by 1 to 2 periods (5 ms late: 21.7 ms) and
  the next comes sooner (11.7 ms), where the console's rule holds the picture before for two periods (33.3 ms). The old
  project's `pace` (`runtime/nvn_api_obj.c:742-751` at cf470a7a: "Late by less than a period: present at once and keep
  the phase") and mkw-recomp's pacer do this.
- `slot`: it takes the next slot, as the console's display shows a late picture at the next vertical blank: the picture
  before stays on screen two periods.

The end of the run logs the window's late presents ("N a little late (shown at once)" or "(next slot)", "N a period
late or more (new phase)").

`low-latency = on` (mkw-recomp's `frame_jit.c`, ported: `nvn_pace.c`): `AcquireTexture` also waits until the next
slot minus what a frame needs, the 90th percentile of the last 32 frames' time from the acquire's return to the GPU
finishing the frame (the back end reports each presented frame's GPU done, `gfx_frame_done`), plus 4 ms. The game then
starts its frame later and the picture reaches its slot younger. Until 32 frames are measured, and with no slot yet,
the acquire is not delayed; a slow frame raises the percentile at once. The window logs every 30 s and at the end the
budget and the frames done after their slot ("nvn: low latency ..."); with `off` (the default) the budget is still
measured and logged ("off: measured only").

Both waits, the acquire's and the present thread's for each picture's slot (`vk-present.md#the-frame`), sleep with
`plat_sleep_until` (`precise-wait`, `kernel.md#sleeping-until-a-deadline`).

### Measuring a run

`--frames N` ends the run (exit 0) at the Nth present; `--seconds S` at the first present S seconds after the start
(`runtime/app/frames.c`). Every present writes a row of `<log>-frames.tsv`: the frame, when the display shows it
(`display_ms`), when it was presented (`present_ms`, host time from the start), the presenting thread's CPU time since
its previous present, the whole process's CPU time since the previous present, and the process's memory every 60
frames. The end of the run logs one line: frames presented, time, average and maximum time between presents, presents
more than 17 ms apart, the presenting thread's CPU per frame, process CPU, memory now and peak; then the window's
presents, late presents and new phases, and the back end's submissions. With `--gpu vulkan` the back end adds
`<log>-vk-frames.tsv` (when each frame was done and shown, its GPU work, and the back end's work since the frame
before) and `tools/gfx/frame_stats.py` gives per-scene statistics from both tables (`vk-present.md#frame-statistics`).

## What the console does

The driver writes GPU methods; the GPU runs queues in parallel with real dependencies between them; syncs signal when
the GPU passes them; the display scans out at the TV's refresh (60 Hz docked) and returns buffers through the
compositor.

## What we do the same and where we differ

- Same: submission order per queue; handle lifetimes; when the memory callback comes (within the record sizes); sync
  results and timeouts; present intervals and the 60 Hz slot rule; acquire returning a texture only once it is off
  screen.
- Different: one timeline for every queue; a `FenceSync` recorded in a command buffer takes the value of its whole
  submission (signals no earlier than on the console, possibly later); the sync given to `AcquireTexture` is signaled
  when the call returns (the console's may signal later, letting the CPU run a little further ahead); the display is a
  clock, not a screen.
- Vulkan (phase 5c): a submission's value completes when the GPU has executed it (one timeline semaphore, the
  completion thread publishing values in order, `vk-backend.md#threads`); the present thread shows each frame at the
  display slot this page's clock gave it (in every present mode, `vk-present.md#present-mode`), so the game's pacing
  and the window's are the same clock.
  Measured on the route to the main menu: 60.0 fps in the movie, title and main menu, 59.9 on the practice court
  (`vk-present.md#measured`).

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `frames` | `MTF_FRAMES` | 0 | end the run (exit 0) after this many presented frames; 0: no limit |
| `seconds` | `MTF_SECONDS` | 0 | end the run (exit 0) at the first present this many seconds after the start; 0: no limit |

## How to test it

Self-tests (`runtime/tests/test_gfx.c`):

- `gfx-nvn-submit`: a command buffer with command and control memory records `ReportValue` and `CopyBufferToBuffer`;
  nothing happens before the submit; after it, the value is written and the copy landed in a CPU_NO_ACCESS pool; a
  sync never fenced times out at once; fenced, it is already signaled; `Finish` returns; (phase 5a3) two handles that
  fill a control chunk of 32 bytes stay live when the next chunk is added, and are retired when their own chunk is
  added again.
- `gfx-nvn-window`: a texture's storage size; a window of two textures; three acquires hand them out in turn at
  interval 0; `SetPresentInterval(1)` reaches the window's field at +0x28; a present right after the
  previous one is shown exactly one 60 Hz period (16,666,667 ns) later.

## Known problems

- `nvnQueueWaitSync` on a sync another queue fences later is not waited for (one timeline). Seen once in the boot
  ("a queue waits for a sync not fenced yet").
- Phase 5a3: the route to the main menu presents 7,159 frames in 120 s, 16.70 ms apart on average, 89.89 ms the
  longest; 2,551 presents came more than 17 ms after the one before, but that is the game's call jitter around the
  vsync: the display slots (`display_ms`) missed are the window's 13 a little late and 3 a period late or more, all
  in the movie and the loads. In the main menu (50 to 120 s, from `<log>-frames.tsv`): 4,200 frames, 60.00 a second,
  every one shown 16.67 ms after the one before (none late); presents 24.12 ms apart at most
  (`docs/dev/game/boot.md#phase-5a3-to-the-main-menu`). Why the late slots at the loads are late was not measured.
- The 60 Hz clock is fixed: a TV at another refresh rate is not modelled.

## Code files

`runtime/gfx/nvn/nvn_cmd.h`, `nvn_cmd_sig.inc`, `nvn_cmdrec.c`, `nvn_cmdbuf.c/.h`, `nvn_queue.c`, `nvn_sync.c`,
`nvn_window.c`, `nvn_work.h`; `runtime/app/frames.c/.h`; `runtime/tests/test_gfx.c`.
