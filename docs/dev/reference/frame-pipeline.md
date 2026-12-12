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

The display is a host clock at 60 Hz (`nvn_pace.c`). Where its slots sit is the `slot-phase` setting.

**`fixed`, the console's clock** (`nvn_pace_slot`). A present takes a slot one period times the interval after the
previous slot; interval 0 shows at once; a present late by a period or more starts a new phase at its own time. A
present late by less than a period takes the next slot, as the console's display shows a late picture at the next
vertical blank: the picture before stays on screen two periods. The phase is wherever the first present (or the last
new phase) put it.

**`follow`, the slots follow the game's present** (`nvn_pace_follow`, plano-17 M1). This game paces itself: its main
thread sleeps every frame to its own 60 Hz clock (6.75 ms a frame in the main menu; the window's `AcquireTexture`
waited in 49 of 1,600 frames), so the slot clock is a second 60 Hz clock on the same counter: the two do not drift,
but the distance between them is chance, and a finished picture waits that distance. Measured on 2026-12-10 with
`fixed` (`#measured-slot-phase`): a median 12.3 ms, anywhere from 0.2 to 20.8 ms inside one run, moving after each of
the game's slow frames. Default: `fixed` (`follow` is not yet judged: `#measured-slot-phase`). `follow` moves the phase, not the rule:

- The target: what a picture needs from the game's present call to its GPU work done, the back end's 95th percentile
  over its last 64 paced frames (`GfxBackend.present_cost`, `vk-present.md#the-frame`), plus 2 ms (the game's own
  present jitter, p5 to p95 -1.5 to +1.1 ms around its clock, and the present thread's wake), kept between 2 and 8 ms.
  While the back end knows fewer than 16 frames, 8 ms.
- A present on time (at or before its slot, the previous slot plus interval periods) takes that slot moved toward
  "present + target" by an eighth of the difference, at most 0.25 ms: the spacing of the pictures changes by 1.5 % at
  most, and 12 ms too early shrink to the target in about 0.8 s.
- A present late for its slot is shown a target after the present, and that becomes the phase: the picture before
  stays a little longer instead of a whole period more (the console's rule held it 33 ms).
- The first present: a target after it. Interval 0: at once. Interval 2 (30 fps): the same rule, two periods apart.
- A present whose texture the game had to wait for in `AcquireTexture` keeps its slot on the grid (counted "kept on
  the grid"). A texture comes back at its replacement's slot, so moving slots earlier lets the game acquire earlier:
  a game paced by the window alone (no limiter of its own) would follow the slots ever earlier, 0.25 ms a frame, and
  run at 60.9 fps. When the acquire waited, the slots pace the game, as the console's vertical blank does, and the
  grid stays. (Not in the plan: added because the rule moves the clock that hands textures back.)

What the game sees: the same calls, results and present intervals; a texture comes back at its replacement's slot in
both modes, so with `follow` its `AcquireTexture` waits less often (the slot is closer to the present). Neither phase is
the console's: on the console the vertical blank's distance to the game's own clock is set by the hardware, and is as
unknown to us as `fixed`'s chance phase.

`slot-phase` is live: the applier (`nvn_pace_settings`, registered by `main.c`) sets the module's copy and the next
present uses the other rule from the phase the last one left. The end of the run logs the window's late presents and,
with `follow`, how many slots moved earlier, later, and stayed on the grid.

Two other rules were built, measured and removed (the numbers: `vk-present.md#measured`,
`docs/research/present-modes.md#what-v2-measured`); `follow` differs from both: it neither delays the acquire nor keeps
a phase the game left, it moves the phase toward the game's:

- Showing such a frame at once and keeping the phase (the old project's `pace`, mkw-recomp's pacer; setting
  `late-frame = now`). In this game it showed pictures off the 60 Hz grid far more often than the console's rule in
  every comparison; the log counted 1,539 to 3,985 presents "a little late" in each of those runs of about 7,400 to
  7,800 frames.
- Delaying `AcquireTexture` until the next slot minus what a frame needs (mkw-recomp's `frame_jit.c`; setting
  `low-latency`). The budget measured on this route, 31.7 ms, is over one period, so it could not act.

The end of the run logs the window's late presents ("N a little late (next slot)", or with `follow` "(shown a target
after the present)", and "N a period late or more (new phase)"), and with `follow` a second line: slots moved earlier
and later, the sum of the moves, and slots kept on the grid.

The two waits, the acquire's and the present thread's for each picture's slot (`vk-present.md#the-frame`), sleep with
`plat_sleep_until` (`precise-wait`, `kernel.md#sleeping-until-a-deadline`).

The host has its own copy of the guest picture. With effective VRR and FIFO it may hand off that copy at GPU
readiness. The front end still computes every NVN display slot, including when it can give a texture back.
Capture replay retains its recorded clock. [Host wait decisions](vk-present.md#variable-refresh).

### Measured slot-phase

**Not judged.** plano-17's acceptance for `follow` (written before the code; press to first picture, the wait for the
slot, the spacing, the serve route: `docs/tested/settings.md#present-pacing`) needs a monitor that is on: the press
to picture time is read from the desktop's own pictures. On 2026-12-10 from about 20:54 this PC's monitor was off
(Windows listed no monitor present; an input sent by a program did not bring it back), and the game ran differently
then (below). So `fixed` stays the default; `follow` is an option until the pass runs.

Machine: i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11 Pro 10.0.26200, monitor 2560 x 1440 at 164.55 Hz (VRR), FIFO.
Route: the main menu with a copy of a save, 30 scripted presses (left and right, 0.8 to 1.15 s apart) from 45 s.

With `fixed` and the monitor on (plano-17's analysis, 2026-12-10 19:07 to 19:47, three runs, the tree of that day,
the window 624 x 361 in a corner): a press to the first picture that shows it, median 46.0 ms (p10 36.4, p90 57.8;
90 presses); the wait from the GPU done to shown of that picture, median 12.3 ms, from 0.2 to 20.8; the game's
present call to its GPU work done, p50 1.53, p90 4.57, p95 6.39 ms.

With the monitor off (2026-12-10 21:05 to 21:25, this branch's build; for the mechanism only, not for any rule),
frames from 2700 (the press window): GPU done to shown, and the present call to GPU done:

| Run | Settings | done to shown p10 / p50 / p90 ms | present to done p95 ms | late presents (log) |
|---|---|---|---|---|
| 1 | `fixed` | 4.87 / 14.85 / 17.03 | 4.36 | 66 (next slot) |
| 2 | `follow` | 1.75 / 7.58 / 13.47 | 4.30 | 316 (a target after the present) |
| 3 | `fixed` | 4.61 / 15.45 / 17.06 | 4.45 | 81 |
| 4 | the owner's settings (pt-BR, full screen, performance monitor at Dev), the build before this branch | 4.17 / 14.19 / 16.85 | | 105 |
| 5 | the owner's settings, `fixed` | 1.16 / 9.61 / 15.41 | 4.83 | 13 |
| 6 | the owner's settings, `follow` | 1.83 / 7.92 / 12.93 | 5.02 | 313 |

In those runs the game's own presents were far less even than with the monitor on: from frame 2700, 338 to 520 of
its present intervals were over 22 ms (40 to 62 in the runs with the monitor on, and in one run at 20:55 with it
off), and a frame's GPU work was 1.73 ms (0.66). What `follow` did there, from its log line: 3,254 slots moved
earlier and 799 later, 261 kept on the grid, 316 presents late for their slot. A late present moves the phase by
its lateness; the game's next presents come back on its own clock, so the lead is that much over the target, and the
0.25 ms bound takes up to about 40 frames to give it back. That is where `follow`'s p90 (12.9 to 13.5 ms) comes from.
With the monitor on the game had 13 to 22 slow frames in such a run, not hundreds; whether `follow` then meets the
acceptance (a p90 of 9 ms or less among others) is what the pass has to show.

If it does not, the variant to measure next: keep the phase the game's on-time presents give and show only the late
picture a target after its present. Its known cost is the one `late-frame = now` had: two steps off the 60 Hz grid
around each late picture.

### Measuring a run

`--frames N` ends the run (exit 0) at the Nth present; `--seconds S` at the first present S seconds after the start
(`runtime/app/frames.c`). Every present writes a row of `<log>-frames.tsv`: the frame, when the display shows it
(`display_ms`), when it was presented (`present_ms`, host time from the start), the presenting thread's CPU time since
its previous present, the whole process's CPU time since the previous present, and the process's memory every 60
frames. After memory come the kernel sleep counts, mutex hand-over total and maximum, kernel-lock contention, and
finally mutex spin hand-overs, timeouts and elapsed ms.
The column definitions and end-of-run histogram are in [Wait counters](threads.md#wait-counters).
The frame summary logs frames presented, time, average and maximum time between presents, presents
more than 17 ms apart, the presenting thread's CPU per frame, process CPU, memory now and peak; then the window's
presents, late presents and new phases, and the back end's submissions. With `--gpu vulkan` the back end adds
`<log>-vk-frames.tsv` (when each frame was done and shown, its GPU work, and the back end's work since the frame
before) and `tools/gfx/frame_stats.py` gives per-scene statistics from both tables (`vk-present.md#frame-statistics`).

## Frame link

`--frame-link 1` (Advanced → Diagnostics, restart) writes `<log>-frame-link.tsv` beside the two frame tables.
It measures from the host's sample of guest-visible controller state to the first Vulkan presentation that could
carry that input. Desktop capture or a display measurement is needed to establish when a visible response arrived.

**Guest boundaries.** The 1.1.1 NRO counts passes through its main loop and has a branch that bypasses drawing.
For the matching build ID, the lifter locates the loop containing the counted pass at NRO+0x11f974c and the interval
update at +0x11f98b4. It emits observers at the loop head and on the edge that can reach the interval update before
the next pass. The generated NRO manifest records `frame_link_loops`. Check that the count is one. A pass gets a
step ID even if it skips drawing. The draw edge opens a base-picture ID. The bypass edge records `skip` with frame
zero. A drawn step without a matching guest present has a draw row and no corresponding picture row. The acquired
window texture carries its known draw ID to the presenting producer. A guest present outside the observed draw
gets its own picture ID and an uncertain link.

The console supplies HID through shared memory. The sampler compares the buttons, sticks, style and attributes it
publishes after controller mapping and menu filtering. The host timestamp is taken when the pad sample returns. For
merged devices it is the last contributing sample in the round. A disconnect without a remaining device uses the
publication time.
A live latency session marks input at entry to the lifted `GetNpadState` reader.
Five optional diagnostic import wrappers run the original lifted `GetNpadState` and record its output sampling number and
button mask at return. The join assigns each returned sample to the most recent change on that pad at or before
that sampling number, checking the style and mask. A change superseded between reads can stay unread.

**Recorder and display.** A timeline job captures its association at publication. A worker without the owning
step can report the frame active at publication only as a candidate. A deferred background job carries frame zero.
Replay timestamps bracket CPU recording through the return of the Vulkan submit. Prep and main command buffers and
one-shot submits retain their job identity. A completed timestamp query supplies an independent GPU duration.
The window's console slot follows the picture into the present thread. For a driver-paced picture the Vulkan
frames table also records its host deadline, phase, slack and misses. Join `window_frame` to its `frame`.
[Frame statistics](vk-present.md#frame-statistics). Each accepted WSI call has a start and end
row. The same picture presented again keeps its ID across a swapchain recreation. The diagnostic adds no waits,
signals, deadlines or file writes to HID, guest, replay or present hooks. Only the writer thread drains the rings.
Off is the default. The file, writer, rings and HID wrappers are created only when enabled.

| TSV column | Meaning |
|---|---|
| `event` | `sample`, `read`, `step`, `draw`, `skip`, `picture`; publication (`queue`, `queue-picture`, `queue-call`, `background`); `replay-start/end`, `submit-pre`, `submit`, `one-shot`, `gpu`; display events below; terminal `end`. |
| `ns` | Monotonic host nanoseconds. For `flip`, `repeat` and `flip-failed`, just before the WSI call under the queue lock. `flip-end` is immediately after its return. Rings can reach disk out of time order. |
| `tid` | Host OS thread ID of the producer. |
| `step` | Run-wide loop pass ID, starting at one. Zero means no identified step. |
| `frame` | Run-wide base-picture ID, starting at one. Zero means no frame association. |
| `uncertain` | One for a candidate association or a missing owner. These rows remain available for timing investigations. |
| `job` | Enqueued Vulkan timeline value. The high bit distinguishes replay calls that have no timeline signal. Zero when inapplicable. |
| `part` | Zero-based command-buffer index for `submit-pre` and `submit`. A one-shot is numbered from one within its job. |
| `slot_ns` | Scheduled slot on the NVN window clock, as in `-vk-frames.tsv`. A repeat retains the base picture's slot. The epoch differs from `ns`. |
| `generation` | Swapchain generation, incremented after each successful creation. Zero before the first. |
| `pad` | Guest NpadIdType on input rows. Player one is zero. |
| `style` | Guest NpadStyleTag bit for the published state or the overload read. |
| `sample` | Per-pad sampling number, including zero. On the terminal `end` row, the count of discarded events. |
| `buttons` | Decimal 64-bit guest button mask. A stick or connection change can leave it unchanged. |
| `image` | Zero-based swapchain image index on the blit and flip rows. |
| `gpu_ns` | Device-measured duration for the job, on `gpu` rows. A missing query result leaves the row absent. |
| `window_frame` | Existing per-window frame counter on present-job and display rows, for comparison with `-vk-frames.tsv`. |

Display events include `blit-submit`, `flip`, `repeat`, `flip-failed` and `flip-end`. Surface and picture failures
are visible as `no-view`, `empty-crop`, `no-window`, `no-swapchain`, `acquire-missed` or `acquire-remake`. A picture the provider slot did not show is `slot-replaced` (a newer
picture took the slot, written when the older is released) or `slot-expired` (no slot inside its bound); the row
keeps the job and `window_frame`, so the frame table's `slot_replaced` and `slot_expired` can be matched to it.
Numeric fields outside their event's meaning are zero. A trace can buffer 2,048 rows per producer for up to 128
producer threads. The join rejects a missing footer or any lost rows. Reduce competing disk traffic and repeat
the measurement if the writer fell behind.

**Analysis and verification.** Run `uv run python tools/gfx/frame_link.py <log>-frame-link.tsv`. Stdout has a row per
change (press, release or other state), with the first read, first eligible draw and first successful flip for that
picture. Stderr gives p10/p50/p90 sample-to-flip in milliseconds for known presses. Unread, uncertain, unflipped
and unfinished links remain in the table. A read during drawing is uncertain. Crossing into a later step needs an explicit skip for every intervening pass.

`--selftest=present-frame-link` checks 20,000 synthetic steps, two producers, split jobs, skipped draws, a pause and
a repeat across a generation change. The enabled and disabled streams use the real fixed-slot rule and NVN signal
values. `uv run python -m unittest tests.test_frame_link` checks the offline join. The paired menu/serve acceptance
criteria are in `docs/tested/settings.md#frame-link`. The loop coverage and the first-read/first-submit order on
those routes await game measurements.

The owner is `runtime/core/base/frame_link.c/.h`. The hooks are in `recomp/gen.py`, `runtime/input/npad.c`,
`runtime/sdk/override/ov_hid_trace.c`, `runtime/gfx/nvn/nvn_window.c` and the Vulkan files `vk_sync.c`,
`vk_gputime.c` and `vk_present.c`. The composition root opens and closes the run in `runtime/app/main.c`.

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
  completion thread publishing values in order, `vk-backend.md#threads`); the present thread uses the console deadline, a provider slot or GPU readiness according to the
  [host presentation policy](vk-present.md#variable-refresh).
  Measured on the route to the main menu: 60.0 fps in the movie, title and main menu, 59.9 on the practice court
  (`vk-present.md#measured`).

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `slot-phase` | `MTF_SLOT_PHASE` | `fixed` | where the 60 Hz display slots sit: `fixed` (the console's clock) or `follow` (a target after the game's present, moved 0.25 ms a frame at most); a menu row (Advanced, Pacing), live (`#pacing`) |
| `frames` | `MTF_FRAMES` | 0 | end the run (exit 0) after this many presented frames; 0: no limit |
| `seconds` | `MTF_SECONDS` | 0 | end the run (exit 0) at the first present this many seconds after the start; 0: no limit |

## How to test it

Self-tests (`runtime/tests/test_gfx.c`):

- `gfx-nvn-submit`: a command buffer with command and control memory records `ReportValue` and `CopyBufferToBuffer`;
  nothing happens before the submit; after it, the value is written and the copy landed in a CPU_NO_ACCESS pool; a
  sync never fenced times out at once; fenced, it is already signaled; `Finish` returns; (phase 5a3) two handles that
  fill a control chunk of 32 bytes stay live when the next chunk is added, and are retired when their own chunk is
  added again.
- `present-slot-follow` (`runtime/tests/test_present.c`): `follow` on a made-up clock: the target's formula and
  clamps; a game 20 ms ahead of its slot moved 0.25 ms a present for 50 presents and then to the target, no step more
  than 0.25 ms off the period; a game 3 ms later for good moved later the same way; a late present shown a target
  after it; a period late counted as a new phase; a present whose acquire waited kept on the grid; interval 2 and 0;
  and `fixed` against a frozen copy of the rule before `slot-phase` on 20,000 made-up presents (late, very late,
  interval 0, 1 and 2): the same slots and counts.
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
- `follow` keeps a slot on the grid when the game's acquire of its texture waited. If the game's own clock left its
  presents more than a period before their slots for good (every acquire waiting), `follow` would stay on that phase
  as `fixed` does, until a late present re-phases it. Not seen in the measured runs (their "kept on the grid" counts:
  `#measured-slot-phase`).
- `follow` is not judged: plano-17's pass needs the monitor on and was not run (`#measured-slot-phase`).
- `follow` on a 60 Hz monitor under FIFO: not measured (no such monitor here). There the monitor's vertical blank
  decides, and the slot's phase against it is not known to us.
- `follow` re-phases at a late present, and this game's next presents return to its own clock: the slots then wait
  the lateness over the target for up to about 40 frames (`#measured-slot-phase`).

## Code files

`runtime/gfx/nvn/nvn_cmd.h`, `nvn_cmd_sig.inc`, `nvn_cmdrec.c`, `nvn_cmdbuf.c/.h`, `nvn_queue.c`, `nvn_sync.c`,
`nvn_window.c`, `nvn_pace.c/.h` (the slots, `slot-phase`), `nvn_work.h`; `runtime/app/frames.c/.h`;
`runtime/tests/test_gfx.c`, `runtime/tests/test_present.c`.
