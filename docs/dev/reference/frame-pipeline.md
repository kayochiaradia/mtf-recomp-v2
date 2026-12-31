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
as command bytes; 16 control bytes per handle and per called handle), so the callback for control memory comes
when the console's would. For command memory it comes only when the buffer has none
([why](threads.md#asking-for-command-memory-only-once)). `GetCommandMemoryUsed`, `GetControlMemoryUsed` and the free-space getters answer from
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

Recording marks commands whose parameters are already final. Each handle tracks deferred arrays and
command-buffer fences, including those copied or called from another handle. A single finished stream
without deferred arrays is lent to the back end as it is ([the copies of a recording](#the-copies-of-a-recording)).
A ready handle in a longer submission is copied as a block. For a mixed
handle, only records with deferred bytes are expanded and their final partial word is padded with zeros.
Every submission reads those bytes again. The final sync walk is required only if some handle recorded a
fence. The value attached to it, waits and ordering do not depend on who holds the bytes.

### The copies of a recording

The way of a record's bytes from the game's call to the replay, and what `nvn-share` (default 1) leaves of it:

| Step | Where, which lock | `nvn-share` 0 | 1 |
|---|---|---|---|
| the call's arguments into the command buffer's block | `nvn_cmdrec.c`, none | written | written |
| `EndRecording` | `nvn_cmdbuf.c` `finish_records`, none | copied out | the block itself goes over from 32 KiB, when at least half full and at most 4 MiB; copied otherwise |
| `CallCommands`, `CopyCommands` | `nvn_cmdbuf.c` `inline_handles`, none | copied into the caller, once a nesting level | the same |
| a submission of several handles, or with deferred arrays | `nvn_queue.c` `resolve`, the work lock | copied into one stream | the same, into a block of its own that is then lent |
| a submission of one finished handle | `nvn_queue.c`, the work lock | read in place | read in place |
| the back end's job | the back end's `submit`, the work lock | copied | lent, when the back end keeps it |

A recording (`NvnRec`) counts who holds it (`nvn_stream.c`): its handle until the control memory is added again, the
submission while it runs, and a back end that reads later. `GfxSubmit.owner` names it; `submit` calls
`gfx_stream_keep` and reads `s.ops` where it is, on any thread, until `gfx_stream_drop`. A back end that ignores the
owner copies as before: the null and capture back ends read inside `submit` and need neither.

Why the reader never sees changed bytes: only a command buffer writes records, into the block it has. A block that went
over is no longer the command buffer's; the next record takes another. Nothing in the runtime writes a finished
recording: deferred arrays are read into a new stream at each submission, not into the recording. Recording again,
adding the control memory again and `Finalize` take only their own hold; the bytes are freed, or their block used
again, when the last holder lets go. The same handle submitted several times is one recording held several times.

Calls stay copies. By reference they would put a record into the stream that every reader must follow (the replay, its
split into parts, the capture, the null back end), and they run on the recording threads, in the step before the
submission, not between the game's wait and its present.

`nvn-share` 2 also copies the bytes at the first submission and compares them when the same recording is submitted
again, when the back end has read it (`gfx_stream_check`) and when it lets go; a difference is said in the log with its
byte.

The end-of-run log has the bytes and times a frame: `nvnQueueSubmitCommands` (calls, records, time, the time waiting
for its lock, what it copied, what it left the back end to copy), the submissions of 256 KiB or more with the time from
the end of the game's last sync wait to them, and the recordings (copied out, handed over, copied by calls). It costs
two or three clock reads a submission and a few atomic additions a recording.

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
An [early submission](vk-backend.md#early-submission) emits `submit-prefix` with the same job ID.
The final `submit` still owns completion and the GPU row adds both durations.
The window's console slot follows the picture into the present thread. For a driver-paced picture the Vulkan
frames table also records its host deadline, phase, slack and misses. Join `window_frame` to its `frame`.
[Frame statistics](vk-present.md#frame-statistics). Each accepted WSI call has a start and end
row. The same picture presented again keeps its ID across a swapchain recreation. The diagnostic adds no waits,
signals, deadlines or file writes to HID, guest, replay or present hooks. Only the writer thread drains the rings.
Off is the default. The file, writer, rings and HID wrappers are created only when enabled.

| TSV column | Meaning |
|---|---|
| `event` | `sample`, `read`, `step`, `draw`, `skip`, `picture`; publication (`queue`, `queue-picture`, `queue-call`, `background`); `replay-start/end`, `submit-prefix`, `submit-pre`, `submit`, `one-shot`, `gpu`; display events below; terminal `end`. |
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

## Steps without a picture

The game steps 60 times a second whatever the PC draws: its physics, timers and animations count steps, not time
(run r5: the game's limiter at 30 steps a second played the match at half speed, score for score at the same step as
at 60). A step without a picture runs the step whole and shows nothing. The runs this section names (r2, g0, packet
G...) are listed with their machine and numbers in `#runs-of-steps-without-a-picture`.

- **Where each step is decided.** The generator calls `draw_skip_point` at `NRO+0x11F8748` of the game's frame
  function (`recomp/versions.py` `DRAW_SKIP_SITES`), after the wait for the previous step's submit jobs and before
  this step's. A step without a picture sets `rt_draw_skip`, and at the frame's end the generated code takes it from
  `0x11F9784` straight to `0x11F98D4`: past the present and what belongs to it (`#the-end-of-a-frame`). Everything
  else runs, the submissions included: skipping them (the game's own path at its four submit tests) lost the glyph
  uploads made in such a step, and menu text lost letters (run r9 against r11). The generator refuses a bypass
  that does not start at a plain instruction and come back right after a call (the acquire's), gives the edge to the
  plans of the flags and of the registers kept in locals, and the manifest must count 2 sites; it refuses a bypass
  that leaves at an instruction writing the flags ([site tables](lifter.md#site-tables)).
- **How many.** One picture every `interval` steps (`runtime/core/base/draw_skip.c`). `game-speed = per-frame` (the
  console's way): the interval is the frame-rate cap's (60: 1, 30: 2) and the game's own limiter paces the steps (slow
  motion when the PC falls behind, as on the console). `game-speed = realtime` (the default since 2026-12-22, the owner's
  decision: a slow PC loses pictures, not the match's speed; Longshot's default too): the runtime's step clock replaces the
  game's limiter (`#step-clock`) and the policy (`#policy`) moves the interval between the cap's and 4. Both settings
  apply live (`runtime/core/base/step_settings.c`: read as the table checks them; a value it does not list, from the
  command line or an environment variable, warns and reads as the default).
- **Counts.** The end of the run logs `steps: N, M without a picture, K ended by a present`: K steps whose "no
  picture" a present ended (`#the-scope-of-no-picture`).

### Light replay

A step without a picture is replayed light: the replay leaves out the work the next picture draws again, so the step
costs the GPU almost nothing. It is on whenever a step has no picture, whatever set the interval (`frame-rate-cap =
30`, the policy of `realtime`); `per-frame` at 60 has no such step and replays as before. The rule is
`runtime/gfx/vk/vk_light_rule.c` (pure, self-tested), applied to the replay's commands by `vk_light.c`; submissions
carry their step and whether it shows a picture (`GfxSubmit.step`, `.no_picture`, set in `nvn_queue.c`).

What a step's commands hold besides its picture (measured, investigation D):

- the game records a step's commands on worker threads after the step's first two submissions, so the two large
  submissions that follow a decision carry what the step before recorded;
- copies of a buffer into a texture (glyph uploads), copies of a texture into a buffer the game reads back, and
  dispatches whose results the game reads back: one of them decides how many shadow casters the next step draws;
- draws into textures that are not drawn every step: the score digits of the HUD are drawn once when they change, and
  from the match on a set of small targets is drawn every other step only;
- final clears that prepare the next step's targets (the shadow array, the scene depth);
- the stadium's big screen: drawn into every step, not redrawn whole every step.

The game's own branch (its screen byte clear at the decision: no submission at all) loses every one of these for the
skipped step, and saves no recording: the game records the step's commands all the same and never submits them
(letters missing and the speed display blank in investigation D). It stays unused.

The rule, in a step without a picture:

- **Draws.** A draw runs when its program writes storage (or its shaders are not loaded yet: in doubt, run), or when
  a target of it that the window does not present is occasional: not drawn in each of the 16 steps before
  (`#the-16-step-window`), also when its other targets are drawn every step (counted: `also into one drawn every
  step` in the log). The others are left out: draws into targets the game draws every step, into the window's
  pictures, without a target. Draws into both kinds come mostly in the 16 steps after a load; what such a draw
  leaves in its occasional target may be all that target ever gets, so it runs.
- **Clears.** A clear of a texture (`ClearColor`, `ClearDepthStencil`, `ClearTexture`) is left out when the texture is
  drawn every step or is one of the window's pictures.
- **Dispatches.** A dispatch is left out when a texture it binds is stale: drawn every step (its draws of this step
  are left out), or its last write was left out (a draw into a target drawn every step, a clear, a dispatch left
  out). Its outputs keep the last picture's values, and a later dispatch of the step that reads them is left out too.
  Run on the last picture's targets, one such dispatch made the game draw about 240 shadow casters in the next step
  instead of 770 (investigation D); left out, the game draws them all, and the next picture's step runs it again. An
  occasional target whose draws the step kept is not stale (the prototype of investigation D took every target drawn
  in the step or the one before as stale). Some programs are dispatched once, at a load or a phase of the match (a
  29x1x1 one reading the HUD's character portraits when their opening animation ends; 1x1x1 ones reading the scene
  depth and writing buffers): left out on a stale texture, their outputs keep the values from before; the census
  names each one left out and the texture that made it stale.
- **Kept.** Copies (glyph uploads, the 1x1 texture the game reads back), buffer clears and updates, reports, events.

What it does not cover:

- a copy out of a stale texture copies the last picture's content (the census counts them: about one a step in the
  match, the 1x1 texture the game reads back);
- a buffer a dispatch left out would have written is not tracked: a dispatch that reads it and no stale texture runs on
  the last picture's values;
- a target the game draws in 16 steps in a row or more and then stops drawing, its last draws in a step without a
  picture: it keeps the content of the step before. The census counts the reads of such textures by draws that run
  (`stale_reads`): the HUD's 20 character portraits (128x128) after their opening animation of 71 steps, a 950x534
  menu texture after 56 steps; no difference seen in the pictures;
- the first picture of the stage load's loop when its step has no picture (`#the-scope-of-no-picture`): one seen
  (qGrass, a picture every 3 steps, the controls screen), the same as the picture before it.

The end of the run logs `vk light: J jobs of steps without a picture: D draws left out, R run (O into targets not drawn
every step, M of them also into one drawn every step; S for programs that write storage); C clears left out; L
dispatches left out, P run`, and `vk gputime` the GPU time of those submissions apart (`vk_gputime.c`).

### The 16-step window

A target drawn in each of the 16 steps before the current one is one the game draws every step: the next picture
draws it again. The window counts the game's steps, with a picture or without, not time.

- **Why 16.** Investigation D's number, not tuned. The game's regular cadences seen are every step and every other
  step (the small targets of the match); 16 keeps a burst of a few steps (a fade, a load's first steps) running.
- **Scene changes and loads.** A target new after a load, or a texture made again (its state starts empty), has no run:
  its draws run for its first 16 steps (in doubt, run). A target that goes on across the change keeps its run and the
  next picture draws it again. A target the game stops drawing leaves the window at once; when its last draws fell in
  a step without a picture, it keeps the content of the last picture that drew it (`#light-replay`, what it does not
  cover).
- **Pauses.** No step, no change: a held window or a long load leaves every run as it was, and the step clock starting
  again (`#step-clock`) does not touch them.
- **The interval changing.** The runs count in every step, so the policy moving from 1 to 2 or back (or the cap
  changed in the menu) needs no warm-up: the first step without a picture already has 16 steps behind it.
- **The window's pictures.** A texture the window presented is never "every step": the game draws it again whole
  before showing it, so its draws and clears in a step without a picture are left out from its first present on.

### A scene the game comes back to

Behind the settings menu the game keeps drawing into the scene's colour and depth, but not into its other targets.
When the menu closes, the first two still have their 16 steps and the others start from none. Decided target by target,
a step without a picture then ran the draws into all of them and left out the clears, the lights and the dispatch of
the two alone: half a scene, whose brightness and results the game read back. The next pictures were dark, without
direct sunlight, until the 16 steps were over (seen on 2026-12-23 with a picture every 2nd and 3rd step).

So a draw that joins a target drawn every step to one drawn in the step before too, but not yet in 16
(`light_settling`), makes the replay whole for that step and the next. A one-shot target or one drawn every other step
does not count, so a match never stays whole. The log's end line counts the jobs (`replayed whole`).

A step replayed whole draws the scene once more before the picture's own step. The scene producer leaves its draws out
(`vk_scene.c`, `unpictured`): recognised, that first scene ended the frame's view and the picture was shown without
the upscaler.

### The end of a frame

What the game's frame function does once its screen byte is set, from `NRO+0x11F9764` on (read in the 1.1.1 NRO), and
what a step without a picture does of it. The rule: such a step is a frame the game recorded and submitted but did
not present, so only the present and what belongs to it are passed by.

| Offset | What it does | A step without a picture |
|---|---|---|
| `0x11F9764`-`0x11F9780` | the frame index: current = next, next + 1. Resources carry the index of their last use and the deferred queue's entries a frame to run after | runs |
| `0x11F9784`-`0x11F9794` | a countdown of presents to drop | passed by |
| `0x11F9820`-`0x11F98B4` | the present: a callback, the wait for a sync, the interval set to the steps since the last present (5 at most), the present itself | passed by |
| `0x11F98C0`-`0x11F98D0` | the count of steps since the last present back to 0; the next window texture acquired and made the target | passed by: the next present asks for the steps it covers, and a texture acquired and never presented does not come back |
| `0x11F98D8`-`0x11F98E0` | `0x11D0F14`, the swap of the transient pools: the manager's buffer index flips (0, 1), its seven pools (two buffers of 128 KiB each) start again at offset 0 of the other buffer | runs |
| `0x11F98E4` | `0x11F9A40`, the deferred queue: runs the entries whose frame is before the current index | runs |
| `0x11F98FC`-`0x11F990C` | the flip of the window object's index (0, 1), whose count is set to 0 every step whatever the byte | runs |

Why the swap must run: besides the manager's seven pools, every render context has a pool of the same kind of its
own. It lets go of its buffer when it ends (`0x11DAD0C`) and at its next begin (`0x11DAFC8`) takes the buffer of the
manager's current index, from offset 0. The contexts fill their pools after the frame's end and the next step
submits the commands recorded from them. With the swap left out (as it was until 2026-12-19, with the whole stretch
from `0x11F9760` on), after the frame's end of a step without a picture every context began again at offset 0 of the
buffer whose commands that step had just submitted, and wrote over it (measured on Waluigi Pinball with a picture
every 2nd step: 12,666 of 12,666 context passes after such a step, none after a step with a picture, none at all with
the swap running). The GPU reads the game's memory when it runs a job, not when the job is submitted
(`vk-memory.md#mirror-refresh`), so that step's job could read the next step's data. A picture drawn every step hid
it: the next picture draws the same things again from a buffer nobody wrote over. What such a step draws once into a
texture did not: the HUD's score digits came out flat, smaller and cut (`docs/dev/symptoms.md`; investigation F).

### The scope of no picture

The stage load presents about 47 pictures inside one step through a loop of its own, which passes neither the decision
point nor the bypass. A present in a step without a picture ends that step's "no picture" (`draw_skip_presented`,
`rt_draw_skip` cleared): what is submitted after it is replayed whole, the loop's next pictures are drawn, and the
step counts as a step with a picture for the policy, for the log's count and for the next decision (the steps without a
picture count again from it). A step's second present on follows a picture: `draw_skip_unpictured_before` is 0 for it,
so the loop's pictures take the chosen pacing, not the one after steps without a picture. Before 2026-12-20 the step
still counted as one without (review of 2026-12-20, finding 9). Only the loop's first picture can miss draws the replay
left out before it.

### Step clock

`game-speed = realtime`: the game's frame limiter (`NRO+0x1261AB8`, `recomp/versions.py` `FRAME_LIMITERS`) returns at
its entry and `frame_limiter_step` paces the step instead (`runtime/core/base/step_limiter.c`: the clock of
`step_pace.c` and the policies of `step_policy.c`, driven by a pure `step_limiter_next` the self-test `step-limiter`
runs on made-up times). The game's limiter
forgives under one period of lateness and loses the rest (run r10: 52.4 steps a second with a 22 ms picture every
other step). The step clock keeps absolute due times 1/60 s apart (1/N in a match at N steps a second, `#step-rate`;
a change of rate starts the due times again from the last step): a late step lets the next ones run without waiting
until they are due again, up to 66.7 ms behind (4 periods of 60 Hz at every rate, 8 steps at 120: Longshot's floor of
15 pictures a second, the number only); past
that the time is given up, as the game gives it up. A step 250 ms after the one before (a load, a held window) starts
the clock again. Its wait gives the core up as the game's `SleepThread` does. `per-frame` leaves the game's limiter as
it is, except with a cap of 30 (below); its state (last tick, kept fraction) is the game's own, and coming back from
the step clock it finds itself late once and starts over.

### Per-frame at 30

With `frame-rate-cap = 30` and `per-frame` the step clock paces the steps without the policies (`steady_next` in
`step_limiter.c`): every picture asked for is drawn. The game's limiter times each step from the one before, so the
step that waits for its picture's slot moved the next ones and the pictures came 25 to 48 ms apart. With the clock:
33.3 ms, 33.7 at the 99th percentile ([measurements](../../research/match-frame-rate-20261222.md)). A step may come up
to one picture (2 periods) late and be made up. Past that the time is lost and the game slows, as `per-frame` says.
Self-test `step-steady`.

### Policy

`realtime` only (`runtime/core/base/step_policy.c`): a ladder of levels, each a rate and the steps a picture. With the
cap at 30 or 60: 60 steps a second and a picture every 1 (30: 2) to 4 steps. With the cap above 60 (`#step-rate`):
first the cap's rate and each lower rate of the menu above 60, with finer rates between them, a picture every step,
then the levels of 60. The policy
moves along it from each step's busy time: from the clock letting the step go to the next limiter, the clock's wait and
the game's wait for the display (`AcquireTexture`, until its picture's slot) left out. Counted in, a step with a picture measured 24.6 ms at one picture
every 2 steps and the policy never came back to 60 on a PC that holds it (run g0). The rules and numbers are
mkw-recomp's `fps_auto.c` (MIT, `THIRD_PARTY_NOTICES.md`, with its fixes 8ca3cf09, 8d0df871 and 86a6e6e8) on this
game's ladder:

- at 60 steps a second, on to the next level when game time is being lost (the last 60 steps took more than 4 % past their
  game time) and the median cycle of the last 8 pictures (a step with a picture and the steps without) is past its
  periods at the level's rate (mkw-recomp's 8 % margin left a 14 ms made-up cost in slow motion: 18.1 ms steps, 54.6 a
  second). One step counts at most 3/4 of that 4 % past its period (30 ms at 60, mkw-recomp's cap of 8ca3cf09), so a
  single hitch under the stall bound does not move it, two in the 60 steps do;
- at 30, once there are 120 steps at that level, require at least 30 of the most recent 60 pairs of steps
  to exceed 33.33 ms before dropping to 20. Use elapsed times including waits, after treating isolated stalls
  as on time and before clipping the loss per step. The pairs span two seconds of game time. A 64-bit history
  starts fresh at each level change. This adapts mkw-recomp #1260 to two steps per picture. In
  `step-policy-rules`, eight slow pictures after 90 steady ones stay at 30 and sustained overload reaches 20.
- above 60 the same loss threshold (4 % of 60 periods) can trigger after 16 samples, twice the length of the
  median window. A single hitch still contributes at most three quarters of the threshold. Keep the half-second
  grace period after a rise. When the median exceeds the current budget and the loss exceeds the threshold, go
  straight to the fastest lower rate that fits, stopping at 60 before considering fewer pictures. At 11 ms per
  step, 120 and 96 both cost game time. The `step-ladder` test reaches 90 in 16 steps instead of 120 steps.
- the menu's rates are up to 25 % apart, so a PC that could do 137 ran at 120. The policy puts rates of its own between
  them, about 5 % apart (4 to 8 %; under a cap of 164: 160, 152, 144, 138, 132, 126, 120, 115...). They are not in the
  menu. A move on takes one only when the cost is within 98 % of its period: at a cost equal to the period no time is
  lost, but the clock's debt is never made up. There are none right above a rate the cap is a whole multiple of (120, 80
  and 60 under 240, 72 under 144, 60 under 120): without variable refresh a display at the cap's rate shows each picture
  for the same number of refreshes there, and for one or two in turn at a rate a little faster. The policy does not know
  whether the refresh is variable, so with it those gaps stay whole too. On made-up costs (400 cases of 3 minutes,
  2026-12-23) a cap of 164 gave 110.4 pictures a second against 107.0;
- back a level when the median cycle of the last 2 s fits the level before's (its interval at its rate) with 15 % to
  spare. The rings keep 120 cycles: above 60 that is the last 120 cycles (1 s at 120), not 2 s. Above 60 a move back
  passes over the finer rates to the next one of the menu, or stops at the finer one that fits;
- the way back goes in one move to the fastest level that was kept 5 s before and fits the same way. When the level
  returned to does not hold (a move on within 5 s of it), it is forgotten and the next moves back are a menu rate at
  a time until a level is kept 5 s. At 2 s a level, one second taken by another program left the match below 165 for
  over 20 s (2026-12-22, `step-back-at-once`);
- at 60 with a picture every 3 or 4 steps, also back a level (mkw-recomp's trial of the next faster interval, 8d0df871)
  when the last 60 steps kept their game time (within the 4 %), the cycles fit the level, and a level at least as fast
  as the one tried was kept 5 s since the policy started: where the CPU's clock follows its load, a slower interval
  makes every step slower and the median would never fit the faster one again (mkw-recomp #655). If the faster level
  does not hold, the move on comes within its first seconds and the wait before the next try doubles (below). Before
  2026-12-20 this rule asked for a second in which the clock owed nothing, which never came once the display paces the
  steps (the debt sits at about 3 periods, `#known-problems`; review of 2026-12-20, finding 4);
- after a move back, the new level's first half second is not judged (mkw-recomp 86a6e6e8: the CPU's clock ramps up
  from the slower level's idle);
- after a move on, none back for 5 s; a move on within 5 s of one back doubles that wait, up to 60 s (the seconds
  counted in steps of the level's rate);
- the steps outside the match (menus, cut-scenes, loads, results) have a policy of their own: 60 steps a second and a
  picture every 1 (cap 30: 2) to 4 steps, the same rules. A step is the match's when `step_rate_in_match` says so
  (`#the-match-signal`). The match's policy is fed only by match steps at its level's rate. Before 2026-12-20 one
  policy took both: above 60 it saw no step outside the match and left every picture in, however slow (review of
  2026-12-20, finding 1), and at 30 or 60 a load's long steps carried their level into the match (mkw-recomp's
  `fps_auto_cap`, 8ca3cf09, keeps its controller at 30 outside a race for that reason; here the two policies do it);
- a new cap (the start, or the row changed live) puts a policy at the top of its ladder at the new ladder's top (from
  60 the climb took 2 s a level, 8 s to 120: run t240); a policy lower down keeps its level, the PC being behind;
- a stall (a step past 133 ms, twice what 4 steps hold: a shader built, a load) after steps that fit does not count,
  up to 20 s of them; its time stands for one period of the level's rate;
- turned off and on again, the decision starts from where the policies start (a picture every step, the cap's rate)
  until the clock's first step sets them (before 2026-12-20 it read the last turn's values for one step: review of
  2026-12-20, finding 8);
- never fewer steps per picture than the cap's (`frame-rate-cap = 30`: at least 2).

The thresholds are starting points: tuning them needs a quiet machine (`#known-problems`).

### Pacing after steps without a picture

A present that follows steps without a picture is placed by `nvn_pace_after_skip` (`runtime/gfx/nvn/nvn_pace.c`) in
either `slot-phase`: on time, its slot on the grid; late, a target after the present (follow's target), the phase from
then on. The fixed rule would hold a late picture to the slot after, and the step would cost a whole period more
(run r2). The grid is the game's present interval: the game itself asks for 2 about 1 to 2 s after pictures come
every 2 steps, 3 at every 3, and 1 again after the policy comes back (the log's `nvn: window: present interval`);
until then a present after skipped steps is late on the old grid and shown a target after it.

### Temporal data across steps without a picture

The upscaler's camera and the objects' motion come from the draws of steps with a picture: the motion of the next
picture spans the steps since the last one. The camera cut thresholds (`runtime/gfx/temporal/cut.c`,
`camera_cut_steps`) grow with the steps between the two poses (1 to 4: speed, turn, zoom, near and far planes, the
projection); `vk_scene.c` passes the steps between its evaluations, 1 for a gap past 4 (no picture interval).

### Diagnostics of steps without a picture

Environment variables, read once (`runtime/core/base/draw_skip_diag.c`; the watched bytes and the dump in
`guest_watch.c`, the pad record and replay in `pad_trace.c`; `runtime/gfx/vk/vk_light.c` and its census in
`vk_light_census.c`); not rows of the settings table: the made-up cost sleeps inside the game's present and the forced pattern overrides the policy. They
are what packets E and G kept for the next developer: the forced pattern and the made-up cost make steps without a
picture on any PC, the step log, the watched bytes and the dump are the base of the step counters' census
(`#step-counters`), the pad record and replay make two runs take the same input by step, the flips change a setting
through the menu's path at a known step, `MTF_DIAG_LIGHT=0` and the census tell whether the light replay is at fault.
`MTF_DIAG_STEP_RATE` and `MTF_DIAG_POKE` (packet C) are gone: the setting gives the rate and the runtime writes the
game's limiter's rate itself.

| Variable | Meaning |
|---|---|
| `MTF_DIAG_DRAW_SKIP=N` | force a picture every N-th step only, N from 2 to 4 (the policy's intervals) |
| `MTF_DIAG_DRAW_SKIP_PHASE=N` | the pattern moved by N steps |
| `MTF_DIAG_DRAW_SKIP_FROM=N` | the pattern, the cost, the forced interval and the flips from step N on |
| `MTF_DIAG_DRAW_COST_MS=X` | every present sleeps X ms more (a PC slower to draw a picture, without a busy machine) |
| `MTF_DIAG_DRAW_COST_UNTIL=N` | the made-up cost ends at step N (the PC fast again: the policy must come back) |
| `MTF_DIAG_DRAW_COST_OUTSIDE=1` | the made-up cost only on steps outside the match (a heavy introduction or results screen: the policy outside the match acts, the match's keeps its level) |
| `MTF_DIAG_HITCH=S:MS[:E],...` | one present at step S (or the first after it) sleeps MS ms more, again every E steps when E is given: single slow steps, not a slower PC |
| `MTF_DIAG_STEP_LOG=path` | a row a step: host ns, picture, interval, the clock's debt, the step before's busy time as the policy saw it, pad reads (with `--frame-link 1`), the step's worth in 64ths of a 1/60 s step (`#step-rate`), watched bytes, the game's presents before the step, the step's rate, whether it is in the match (`#the-match-signal`) and the game steps it begins (`rt_step_tick`) |
| `MTF_DIAG_WATCH=item,...` | guest bytes written to the step log, at most 4,096 in all; an item is `hexaddr[>hexoff...]:len`, each `>` reading the 64-bit pointer so far and adding the offset; an address not mapped writes `-` |
| `MTF_DIAG_DUMP=path;lo-hi;item,...` | the same items in binary, a record a step from step lo to hi (u64 step, then per item a mapped byte and its bytes): a census of the game's counters |
| `MTF_DIAG_PRESENT_INTERVAL=N` | every present asks for N display periods |
| `MTF_DIAG_MATCH_EVENTS=path` | the match's hits and full charges as the runtime's vibration sees them, a line each, with why one was refused and the delay to the controller (`input.md#hit-vibration`) |
| `MTF_DIAG_VIBRATION_LOG=path` | every vibration value of the game's that is not still, with the game's step and the npad (`runtime/input/vibration_note.c`) |
| `MTF_DIAG_PAD_RECORD=path`, `MTF_DIAG_PAD_REPLAY=path` | the pad states by step and order, recorded or given back (with `--frame-link 1`) |
| `MTF_DIAG_SPEED_FLIP=N` | from step `_FROM`, every N steps, `game-speed` turned to its other value through the menu's own path (saved, applied live) |
| `MTF_DIAG_CAP_FLIP=N[:V]` | the same for `frame-rate-cap`, between 60 and V (default 30; a value above 60 from the row's list: the match's rate) |
| `MTF_DIAG_SET=S:row=value,...` | at step S the settings row set to value through the menu's own path (any row: GTAO, SMAA, the upscaler and its quality, the window's size), each once, in step order; the log says `set`, `already` or why not |
| `MTF_DIAG_LIGHT=0` | steps without a picture replayed whole: the first check of a picture wrong only with fewer pictures (`#light-replay`) |
| `MTF_DIAG_LIGHT_LOG=path` | the light replay's census: a row a step (jobs, draws and what was left out or kept, clears, dispatches, uploads, copies and those out of a stale texture, reports, reads by draws that ran of a texture whose last write was left out, the first 32 targets drawn, each with its steps in a row before, its draws and those left out); the log names once each compute program, each texture copied into a buffer, each program and texture for which a dispatch was left out, and each texture such a draw read |

### How to test steps without a picture

Self-tests: `step-clock`, `step-clock-rate` (a change of rate while the clock is behind: the new grid from the late
step, the debt neither carried across nor counted as lost), `step-policy`, `step-policy-rules` (back from 3 on kept game time with the display pacing
the steps, only where 2 was kept before; one hitch not a move on, two are; a stall at 120), `step-after-skip`, `step-rate`, `step-match` (the game steps a step begins at
60, 90 and 120, the match signal, the step clock and the display slots at 120), `step-ladder` (the policy's ladder for a
cap of 120: its levels, holding 120, settling lower under a cost, coming back, a cap changed live),
`step-back-at-once` (the held rate back in one move), `step-high-caps` (the live table through 240, a sustained 8 ms cost down to 120 and recovery),
`step-fine-rates` (the policy's rates between the menu's at every cap from 61 to 240, the way back),
`step-limiter` (the
limiter's transitions: per-frame feeds nothing, realtime off then on again resets, the policy outside the match fed
apart, busy without the display wait, a step at another rate not fed, the cap changed while on), `step-default`
(per-frame over 100,000 steps of menus and matches: no wait, no move, one game step a step, the game's floats bit for
bit), `step-load` (realtime at a cap of 120 through a load outside the match, pauses and a stall included: only the
policy outside moves, the match's first step and every one after at 120 with every picture)
(`runtime/tests/test_step.c`); `present-slots-at-n` (`runtime/tests/test_present.c`: the slots at 1/N);
`light-window`, `light-draws`, `light-dispatch`, `light-scope` (`runtime/tests/test_light.c`: the 16-step window, the
draws and clears a step without a picture runs, a scene the game comes back to, the textures a dispatch may read, the cap set to 30 through the menu's
path and a present ending a step's "no picture", the count starting again from it); `gfx-camera-cut-steps` (`runtime/tests/test_camera_math.c`);
`DrawSkipSitesTests` in `tests/test_gen.py` (the decision point and the bypass on one build only, a bypass that is
not the present stretch refused, a point that does not follow a call refused, a bypass leaving at a flag-writing
instruction or a runtime call refused, the registers' plan seeing the bypass, the frame index and the pools' swap
outside it, the frame limiter returning at its entry and given its rate's int, a limiter or rate outside its place
refused); `StepScaleSitesTests` (the float's two stores scaled, a site that is no float store refused);
`StepTickTests` (a counter moved by 0 on a step that begins no game step, a site that is no add or sub of an
unshifted #1 refused, a bypass's leave and rejoin rules, the registers' plan seeing it, one instruction a site of one
table only); `GenTests` (every kind of site emitted through `gen.main` for a supported NRO and compiled, a missing
row or a bad row refused before any C, the emitted counts checked, every supported NRO with a row in every table).
The checks themselves: [lifter.md](lifter.md#site-tables).

In the game (qGrass with the pad states of a recorded run given back by step): a picture every second step from step
1 with `MTF_DIAG_DRAW_SKIP=2` and the shots of the racket choice, the players' introduction and the match (all letters
there; the HUD's score digits with their white and black outline and their stripes in zoomed crops of the two lower
corners, the first thing to look at after a change to `DRAW_SKIP_SITES`); `MTF_GAME_SPEED=realtime` with `MTF_DIAG_DRAW_COST_MS=14` and `22` from the match on, and the step log's steps
per real second; `MTF_DIAG_SPEED_FLIP=600` with the cost for the live switch both ways.

Measured 19/12 (the owner's PC while busy with other work: RTX 5080, driver 621.47, Windows 11; commit 05d5282 plus
the uncommitted tree; packet A), from step 1500, 73.7 s of match: no cost 59.99 steps a second and 60.0 pictures;
14 ms 59.98 and 30.3; 22 ms 59.96 and 20.3 (`per-frame` with 14 ms: 54.6 steps a second). One pad read every step,
with a picture or not. With 14 ms, 2,100 pictures from 30 s all 2 periods apart.

### Step rate

`frame-rate-cap` above 60 (experimental, packet G): in a match the game runs N steps a second, N the cap, each
step draws a picture and is worth 60/N of a game step, so the match keeps its speed in real time with more pictures.
Everything else (the title, the menus, the movies, the loads, the pause, the scenes between games) stays at 60 steps a
second worth one game step each (`#the-match-signal`). Below 60 this is not used: 30 is steps without a picture
(`#steps-without-a-picture`). `runtime/core/base/step_rate.c`.

- **What the game does.** Each match step advances by the game-speed float, the speed byte / 64 of a 1/60 s step (64,
  lower in its own slow motion), recomputed at the top of the step (`NRO+0x1018B20`). The ball turns it into whole
  64ths and sub-steps at most to the next 64th boundary a pass (`NRO+0x1081B40`), so a step worth 128 is two whole
  ball passes; the players turn it into whole 64ths too (`NRO+0x1063078`).
- **What we do.** The generator multiplies the two stores of the computed float (`0x1018FD4`, `0x10DE3C0`; `recomp/versions.py`
  `STEP_SCALE_SITES`, the manifest must count 2) by the step's worth (`runtime/core/base/step_rate.c`); the game's
  slow motion composes with it. The byte itself is left alone: the player code compares it with 64 to start its
  slow-motion camera. When 3840/N 64ths is not whole the steps take its two neighbours in turn (90: 42, 43, 43), as a
  constant 42 would run the match 1.6 % slow. At 60 the float is stored bit for bit.
- **Game steps.** A step begins a game step when its span of game time (in 64ths, from the running sum) holds a
  multiple of 64: `rt_step_tick` is then 1, else 0. At 60 it is 1 every step; at 120 1 and 0 in turn; at 90 1, 1, 0.
  What the game counts in steps counts these instead (`#step-counters`). The running sum is kept at a change of rate,
  so game time goes on without a jump: the first step at a new rate begins a game step only when its span holds a
  multiple of 64, and a second sums to exactly 3840 from the change on (the step's index in the second starts again
  there). Rates below 60 are refused: such a step would begin two game steps, which a counter's `#1` or `#0` cannot
  count (`step-match`, `step-rate`).
- **The cap's values.** 30 and 60 as before; above 60 the values the menu lists (`frame-rate-cap`'s row in
  `cfg_table.toml`, the one list `step_settings.c` and the policy read). The maximum selectable rate is 240.
  Rates above 60 are experimental targets. The PC may sustain a lower rate (`#measured-step-rate`).

### The display's limit

With V-Sync (FIFO, variable refresh included) every picture waits for a refresh of its own, so a match cannot take more
steps a second than the display has refreshes. A cap above that made each step worth 60/N of a rate never reached: with
`per-frame`, a cap of 240 on a 164.55 Hz display ran the match at 69 % of its speed, and finished pictures queued for
the display. `vk_present.c` tells `step_settings.c` the display's rate with each swapchain (`step_settings_display`) and
the match runs at most at its whole part, 164 here and never under 60. The whole part and not the nearest: a step a second
fewer than the refreshes keeps the queue empty, at the price of one picture shown twice every second or two. MAILBOX
and IMMEDIATE have no such limit. The setting keeps the player's value; the log says the rate used. With `realtime` the
limit is the top of the policy's ladder (`#policy`). Tests: `light-scope`, `step-policy`. Measured:
[the match's frame rate](../../research/match-frame-rate-20261222.md#a-cap-above-the-display).


### With another PC

While a Local Play room or a LAN Play request is open (`lan_session`), the cap is at most 60 (`step_settings_session`).
The match's protocol counts steps: with one copy at 165 steps a second and the other at 60, both ended in the game's
"communication error" within 34 steps of the match (2026-12-22, two copies on one PC). With the limit the same match went
on, with one score on both sides, also with a guest at 30 pictures a second, whose steps stay 60. Test: `network-ldn`.

### In the background

`background-30` (off by default) makes the cap 30 while the game's window is open and another has the focus: a picture
every second step, the game's speed as before; a cap above 60 comes back with the focus. The setting changes nothing
else, so a match with others goes on. The idea is mkw-recomp's and Longshot's limit in the background. Off, because a
player who watches the game beside another window would see it drop. Test: `light-scope`.

### The match signal

The match's step stores the game-speed float once a step it runs (`STEP_SCALE_SITES`; `step_rate_scale_bits` counts
the stores). The decision of each step (`draw_skip_point`) takes the count since the last decision: one or more, the
step runs at the cap's rate; none, at 60. So the rate follows the simulation itself, not a list of the game's
screens, and a switch costs at most one step at the old rate. Out of focus (the settings menu, which stands for HOME,
or a library applet in front: `applet.c` calls `step_rate_focus`) the steps run at 60 too: the game still runs its
match step and stores the float behind the settings menu (run vb2: 114 to 118 pictures a second behind it at 120),
but its match stands still (`ui.md#pause`).

Measured on qGrass at 60 (the stores, run g60): none in the title, the menus, the court's load and the players'
introduction; from step 1537 on, every step of the match's phases 3, 4, 5, 10 and 11 (`NRO+0x103BF60`: the serve, the
rally, the point's end and the two phases between points). At 120 (runs e120 and p120): to 60 five steps after Plus
(the pause: no stores while it is open), to 60 in the phases 13 and 19 after a game (the game's end and the scene
before the next one, 208 to 328 and 528 steps), back to 120 at the next game's serve.

Decided:

- **Pause and the settings menu: 60.** The match stands still; Longshot also keeps its pause and menus at 60 or more
  (at least 60: 60 is the game's own rate, and no picture there needs more).
- **Between points (phases 10 and 11): the cap's rate.** The match's step runs and the wipe is drawn; the counters
  that end those phases count game steps (`#step-counters`), so they last as long as at 60.
- **Between games and cut-scenes (phases 13 and 19): 60**, because the match's step does not run there; the same
  rule holds for any scene of the match the census did not see: if it stores the float it runs at N, else at 60.

### Step counters

What counts steps instead of game time runs N/60 times too fast above 60. Each such counter counts game steps instead:
the generator gives its add or sub of an immediate the alternative "the same with 0" on a step that begins no game
step (`recomp/versions.py` `STEP_TICK_SITES`, 68 sites), or passes a stretch by on such a step when the count has an
effect besides itself (`STEP_TICK_BYPASSES`, 12); the manifest counts both. At 60 every step begins a game step and the
game's instruction runs.

| Where | What | Why it is a step counter |
|---|---|---|
| `NRO+0x11117C0` (4) | a player's HUD: the wait before the lost health runs out (it acts at exactly 30, `0x1111C34`), the time of the balloon and of the full gauge's notice (`0x1111CD8`, `0x1111CEC`, `0x1113338`). `0x1113F78`, in a function whose texts look like debug ones, is left | read in the code (2026-12-30), not run above 60 |
| `NRO+0xD1E744` (1) | the talking flower's countdown, which acts at exact values | the same |
| `NRO+0x10187E0` (6) | the match state's step counts +0x300 and +0x910, countdowns +0xF78, +0xA40 and +0xFF0, the count +0x10F8 | the census: twice a game step at 120 |
| `NRO+0x104C0E0` (6) | each player's +0x118, the serve swing's countdown +0x100 (130 at the toss, the swing at 92), +0x2E4, +0x2E6, and the steps a shot button is held, `NRO+0x104F06C` | the census; the serve at 30 never connected (packet C). The last one was read in the code (2026-12-30), not run above 60 |
| `NRO+0x103B37C` (1) | the steps in the current phase (`NRO+0x3E2A168`), in the passes a debug key runs. The ordinary pass counts them at `0x103B538`, which is left: the one reader (`0x103C27C`) only asks whether the count is 0 | the match machine's code |
| `NRO+0x103BF60` (10) | the phases' own counts and countdowns (phase 6 to 39, 7 to 179, 8 and 11: `NRO+0x3E2A158` up and `NRO+0x17995E0` down) | the match machine's code |
| `NRO+0x1063BC0` (4) | the match step's countdown +0x1044 and the ramp +0x1046 it starts (read as `min(1, v/60)` and `v/30`), each player's +0x7E (to 999) | twice a game step at 120 (+0x1046); the code (+0x7E) |
| `NRO+0x11FA2E0` (1) | the game's "run N steps" wait (398 callers): its loop's count | the code |
| bypass `0x1018B50` to `0x1018FA8` | the game's slow motion: its speed byte's ramp (-8 a step under a countdown, -1 a step to 28, then 20, +1 a step back) | the ramp took the same steps at any rate |
| `NRO+0x1183AE4`, `0x1240488` (2) | the steps an effect has left (+0x160 of `0x11839A0`), and those of the match's blur in and out (`0x1240440`) | read in the code (2026-12-30), not run above 60 |
| `NRO+0xE92124` (1) | the 120 steps a computer player gives a walk to a spot while it waits (`0xE91E3C`): a new spot every second at 120, not every two | read in the code (2026-12-30), not run above 60 |
| `NRO+0xEC4500` (5), `0xEC6040` (3), `0xEC2B60` (1) | the line judges' dodge from a ball, 14 steps out and 14 back, 60 aside (their place is worked out from the count); the ball kid's 21 steps before a throw | the same |
| bypass `0xEC2BD8` to `0xEC2C14` | the ball kid's sound at 20 of that count | the same: it would sound at every step that sees 20 |
| bypass `0x1099DB8` to `0x1099DD4` | the sound of a boomerang in the hand, at some values of a count that stands still above 60 between game steps: it sounded twice | read in the code (2026-12-30) |
| bypass `0x1016534` to `0x1016574` | the wipe between points (`NRO+0x10164F4`): the frame of its animation, +1 a step, and the call made at frame 5 | phase 10 took 44 steps at any rate |

| bypass `0x123B3F4` to `0x123B428` | a held button or direction in the game's reading of a controller (`NRO+0x123A884`): it repeats after 19 steps and then every 6 | read in the code (2026-12-31), not run above 60 |
| bypass `0x123CDE0` to `0x123CFF4` | the 299 steps without a controller (`NRO+0x3ED0614`) before the console's controller screen opens: 2.5 s at 120 instead of 5 | the same |

The scenery counts steps outside the match's state, where the census did not look. Two more tables cover what was
found on 2026-12-22, after the owner saw the clouds' shadows cross the court too fast at 165:

| Where | What | What the runtime gives |
|---|---|---|
| `NRO+0x11EB1A0` and `0x11EB760` (`STEP_SECONDS_SITES`, 2) | two pairs of texture offsets moved by speed x 1/60 a step: the shadows of the clouds | 1/60 times the step's worth (`step_rate_seconds_bits`) |
| `NRO+0x11D0B50` (`STEP_FRAME_SITES`, 1) | the count of frames, +0xF0 of the common constants in the six functions that draw by themselves (effects, the 2D); not the scene's materials, below | the count in game steps, with its fraction (`step_rate_frame_bits`) |

The materials of the scene take their time from another block, whose +0xF0 is the scene's own clock (`NRO+0x1296A1C`, a
float that adds 1 a step, copied by `0x1296C20`). Until 2026-12-30 this page said the row above covered them; it did
not, so plants, cloth and water still moved N/60 times too fast. The clock is now a row of `STEP_PART_SITES`
([below](#movements-by-the-step)).

At 60 both are the game's own bits. Measured in the tournament match, the game's 0.02 a second for the second offset:
2.21 times that before (two copies of the game running, about 130 steps a second), 0.999 after, over 12 s at 164.
Reading the memory of a run twice and comparing rates found the second one: a float that grew by 164 a second at 165 and
by 60 at 60.

The census and its reach: a static list of the read, add or sub of 1, write of one field (1,078 sites in the game's
code, 155 reachable by direct calls from the match machine); a dump of the match's static block (its state, the four
players) and the two balls every step of a match at 60 and at 120, the integer fields that move by 1 a step and twice as
often per game step at 120; the phases' lengths in game time. 36 float fields move 1.0 a step at 60 and 0.5 at 120:
timers summed from the game-speed float, already right. Not covered: objects on the heap (the camera, effects, the HUD,
sound), counters written through another register than they were read with (the wipe's frame was found by its
phase's length, not by the list), code reached through virtual calls. The 1/60 of a second is written in 86 places of the game's code; the two above add
it once a step, the rest that were read turn a count of steps into seconds. If the count they read is one a step, what
they drive still runs fast: none was seen, and not all were followed.

What still counts steps (not changed):

- **The two random generators.** The xorshift (`NRO+0x1799960`, one draw a pass of the "run N steps" loop and of the
  frame function) and the match's (state +0x304) draw once a step: twice a game step at 120. Each draw has the same
  distribution; a caller that draws every step for a chance a step would come out twice as often in game time. None was
  found and none is ruled out. Gating them would hand two draws of one step the same number.
- Whatever the census did not reach (above).

### Movements by the step

The census above looked for whole numbers. On 2026-12-23 the owner saw a player walk too fast before the serve with the
frame rate unlocked. The walk moves by a speed eased once a step, `v = 0.7 v + stick x 0.000787`, and never reads the
game-speed float: 28 steps from one end to the other at 60 and at 100 alike, so 1.67 times too fast there. The match's
code was then read for everything that moves by the step (NRO+0x1041C20 to 0x10E6000). The tables are
`STEP_PART_SITES` (87), `STEP_REST_SITES` (16), `STEP_HOLD_SITES` (1), `STEP_WHOLE_SITES` (3 calls), `STEP_KIND_SITES` (1) and the rows marked "packet H" of the two tables above.

With w the part of a game step this step is worth:

| Rule in the game, once a step | Given instead | Where |
|---|---|---|
| `x += k (target - x)` | k becomes 1 - (1 - k)^w | the camera's follow, the pull into the bounds, colours, the ball kid's way back (`0xEC2D8C`) |
| `x = k x`, and `x = 0.9 x + a` | k^w, and a (1 - 0.9^w) / 0.1 | a head turned to the ball |
| `x += a` | a w | fades, the distance pushed back by a strong ball, the HUD's animations (a player's health bar, `0x1111D24`, `0x1111D88`, and the talking flower's balloon, `0xD226A8`, `0xD226EC`, since 2026-12-30), the props of a court, the push of the Forest's plants on a player (`0xDEC1E4`), the fading copies of a player's model (`0x1001588`, `0x1001828`, `0x1001CE4`), the pitch of the replay's turning camera (`0x10E4410`) |
| hair and cloth, a step of 1/60 s | the step w long, the root's speed 1/w, the damping k^w | `NRO+0x1144C00` |
| the walk before the serve | the curve through the game's own points: `rest + (v - rest) 0.7^w`, and the sum of it for the place | `NRO+0x1069680` |
| `n = int(n + speed)` | the whole speed on a step that begins a game step, and on the first | the steps a player has spent in a state: above 60 it stayed at 0 |
| a whole amount or a random draw a step | only on a step that begins a game step | the energy drain, a player on fire, the glides to a place, a computer player's chance |
| a counter of #1 | as `#step-counters` | the computer players' reaction delays and decisions, delayed launches and sounds, the camera's shake |

| a place whose speed already takes the game speed, but is added whole | old + speed x w | the squash of the ball |
| a test "is the game speed below 1" | the game's own speed | the time between two throws of a flower: 60 steps, 30 in slow motion; above 60 it was always 30 |

At 60 every one returns the game's own bits. A computer player's reaction delay counted steps, so above 60 it reacted in
60/N of its time.

**Found by reading the whole code (2026-12-30).** Rows of the kinds above, none run above 60 yet: the balls of the fire
and the ice flower (the wait before each leaves, the length of a step of its flight, the count of its bounce, the time
between throws: `0xFE4B54`, `0xFE4260`, `0xFE6C64`, `0xFE6260`); the falling Thwomp's three waits (`0xFCD100`); the pull
of a point of gravity (`0xFABE40`); the ball's squash and the turn of its drawing (`0x107E4F8`, `0xD3F458`); the scene's
clock (`0x1296A1C`); the offsets of the particles' wind (`0x1183160`); the automatic exposure (`0x12AD660`: what is left
of the way after a step is 2^(-3.32 / its steps), so its exponent takes w, and the 0.001 pushed beside it too). The
player's fade at +0x598 was in the table already (`0x1050CD8`).

**The scene's clock in a replay.** It is kept as a 4-byte float in the state a replay goes back to (`0x10F3740`), and
each replayed step takes the decision kept for its number ([Replays](#replays)), so the replay adds the same amounts and
passes the same values. No reader takes it as a whole number. The freeze of a hit takes 1 off the clock and waits one
whole game step (`0x105B328`, `0x105B560`): the scenery stands still there only when a game step adds exactly 1, which
the parts of its steps do.

**The ball.** Its step cuts at the ends of game steps and applies drag, gravity and spin only there, so its flight was
right. Three things at the edges were not:

- After a contact it waits for the end of the game step (`0x1084480`). Above 60 it dropped the rest of its step and
  then waited the whole of it again: on average a quarter of a game step late at 120. Now the dropped part counts. When
  the end falls inside a step, the ball goes on at that step's end.
- The test that ends a ball at rest (181 steps) asked for a pass of 64 64ths, which a step above 60 never has.
- The countdown that holds the ball (+0x199, 10) ran once a pass.

**The racket meeting the ball.** A stroke counts frames (+0x180; a serve +0x1D8), and the ball is met on one whole
frame: the stroke's (+0x17E), a dive's (+0x1F0), a special shot's (+0x21C), a serve's 9. The aim of the racket at the
ball (+0x384, +0x388) follows it only up to that frame, a dive's window is 1 % of the progress wide, and one test asks for
progress 1.0 itself. At 60 and 120 the steps land on the frame. At 165 (0.36 of a frame a step) they went past it:
contacts at progress 1.004 to 1.018, the racket up to 0.027 to the side and 0.047 below its ball, measured on
2026-12-23. `step_rate_swing` stops the step that would pass the frame on it (`0x107B5C8`, `0x107B5E4`). Measured again
at 144 and 165: every contact at progress 1.0000, the aim's error 0.000 in ordinary strokes. The stroke after the contact
ends less than one step later. It keeps no state, so a replay is the same.

**The players' run** was right: the game itself computes a whole step and takes the scaled part of it (`0x106EC68`).
That blend is linear where the exact one is a power: a friction of 0.7 is 0.7225 a game step at 120. It is the game's own
slow-motion rule and is left alone.

**A strong ball** (Donkey Kong's, and some shots of others) pushes its receiver back and spins the body: timers on the
player, `+0x2A0` (slide and spin) and `+0x29C` (slide alone), started by `0x1070520`. The turn (45° a game step,
`0x106DDE0`), the timers, the place and the "hit_by_ball" animation all take the player's speed `+0x390`, so no row is
needed. Measured on 2026-12-23 against Donkey Kong, four spins at 60 and two at 120 (timer 8): the same turn and timer at
every game step until the timer ends, then 326° against 340° as the heading eases back, 2° apart six steps later. The
slide is 2 % longer at 120 during the spin (5.61 against 5.51 times the starting speed), from the friction blend above.
The animation starts only from a timer of 24; that case was read, not met in a match.

**Below 60** nothing here applies. At 30 the match still runs 60 steps a second and draws every second one (59.8 steps a
second measured, 1,803 of 3,126 without a picture).

Measured on 2026-12-23 (46e6ec7 plus the working tree, i9-11900K, RTX 5080, one route at 60 and at 120, `per-frame`):
the walk before the serve takes 28.0 and 35.0 game steps at both, and its place agrees to 0.001 at every fifth game
step.

#### Whole steps

A court has an object of its own (gimmicks, or the games played behind the court), and so has a special mode; both have
counters and constant moves of every kind, about 230 by a scan. Instead of a row for each, three calls of the match's
step run whole, once a game step (`STEP_WHOLE_SITES`): the update of the court's object, of the mode's and of the ball
feeder. A step that begins no game step passes the call by. On one that does, the call finds the game's own speed float
and a step worth 64, as at 60. Their objects therefore move 60 times a second at any rate. Pictures of two steps in a
row at 120 show everything on the court in both.

#### Ordinary matches

The set rate is for ordinary matches only; every other one stays at 60 steps. `step_rate_kind` reads, just before the
speed float is stored: no Adventure object (`NRO+0x1824B78`), no special-mode object (`0x3E18750`), kind 0x14
(`0x3E4C500`), a mode of -1 to 3 or 0xB (`0x3E4C4FC`), and not a mission (bit 15 of `0x3E4C514`). A mode not known here
falls back to 60. The log says which it is when that changes.

Swing (modes 0xF and 0x10) stays at 60 since 2026-12-30. `NRO+0x105EA20` calls `NRO+0x111A440` once a player's step with
no condition; that keeps the controller's direction in a ring of 128, one a call, and takes the speed of a swing from the
last three. At 120 the same swing of the arm would measure about half as fast against the same limits. To let it back,
the ring, its history and its loss of a tenth a call must move only on a step that begins a game step, and a swing with a
real controller must give the same shots at 60 and at 120.

What keeps the others at 60 is this test and nothing in the game (read in the code, 2026-12-30). The bosses' and trials'
clocks are `int(count + speed)` (`0xF4C220`, `0xF4FB40`, `0xF7CCE0`, `0xF8FA80`), which would stand still at a speed
below 1, but all four are the update of the mode's object, and that call [runs whole](#whole-steps), at speed 1. Nobody
has played those matches above 60, so they stay out until runs at 60 and 120 give the same times. Candidates, in order:
mode 0x1C (the Wonder court) and 0x28 (the Galaxy court with its dangers), where no counter was found outside the call.
Adventure does store the speed float in its overworld, but only the store at `0x1018FD4` counts here as a match, and its
object exists from its start to its end, so all of its 67 matches are refused; 23 pass every other condition, and 18 of
those look like ordinary matches. The Forest (0xE), Pinball (6) and Factory (4) courts of the special matches are ordinary
matches to this test and run at the set rate.

Seen in the story on 2026-12-23 with the cap at 120: the first lesson of the training centre logged `a special match
(kind 0x1d, mode 0x6, ... adventure, its own object): its steps stay at 60` and was played to its goal.

#### Replays

Between points the game goes back to a kept state and runs the match again from the players' input, kept a step under a
number from 0 to 4095 (`0x103BB8C`, `0x10DDF7C`). A replay that began in the other half of a game step gave the computer
player other decisions: at 120 it ended up to 1.02 m from where it had been, in two replays of three. Now each step's
rate, place in the second and phase are kept under the same number, and the replay runs with them, also when it runs two
steps in a frame (`0x103A5E8`) and after a pause (`0x103B4E8`, the match step's start). Three replays of
three at 120, and two of two at 60, then gave the same places for the ball and both players in every step.

#### Left as it is

Not changed: the replay's and the introductions' cameras (`0x10E68E0`, `0x10EA7A8`, `0x10F838C`: machines of equal counts,
not one amount a step; the mixes at `0x10E8B44` have no reader), two lists of particles
that run at a constant rate (`0x118356C`, in the wind's function `0x1183160`: each particle's own steps), a fade over 10 steps at +0x344 of a player (`0x104D9C0`; a plain gate would flicker at its end), a
computer player's coin toss a step (`0x10A6BCC`), the push between two players of a pair (`0x106BE80`), the ring of nine
snapshots at `0x10DE7E8`. Tests: `step-rate`, `tests/test_gen.py`.

Read as counting steps, and left until a run shows they are reached:

| What | What to measure | What the answer decides |
|---|---|---|
| Gusts of wind, `0x1296A84` (its count +0x110) | bit 7 of the byte `NRO+0x3EC0A85` in a match on every court; no code that sets it was found | set on one: its count is a row of `STEP_PART_SITES`. Never: dead code |
| The colour pulse of a court, `0xB4BE04` (it reads the count of frames `0x3ECE3B4`) | the flag at +0x270434 of the object that is +0x748 of the court's, on every court | set on one: the count goes through `step_rate_frame_bits` |
| The squash of the ball types 23 to 25 and 31 (`0x107E628`, `0x107E760`, `0x107E898`), and the fall of the fire flower's third kind (`0xFE4C24`) | the ball's type, and the flower's kind, in ordinary matches with each special racket | met: the same kinds of rows as their neighbours |
| The ball kid's way to a ball and the turn of the judges' and kids' heads (`0xEC2B60`: x 0.7 and at most 0.05 a step, 0.2 of the turn; `0xEBFA74`: x 0.9 a step) | the place of the kid and the turn of a head, a step at a time at 60 and at 120 | quicker at 120: rows of `STEP_PART_SITES` |
| The five stages of the characters' materials, `0xC7D8A0` | the field that counts there, a step at a time at 60 and at 120 | twice as often at 120: a counter |
| The history of eight places of an effect round a player (`0xEB5C20`) | the picture of it at 60 and at 120 | shorter at 120: it needs its own places in between, as holding the shift would make it jump 60 times a second |
| The change of the water's and of the lawn's state (`0x1154BE8`, `0xAE7E04`: 1 added a step) | the flags +0x1EC and +0x2E0 of the two objects; nothing that sets them was found | set: rows `part` of register 1 |
| The fade of far objects (`0x1292484`, `0x12924B4`: 1 of 15 a step) | whether any object leaves 15, on every court | leaves it: rows of their own kind; an add of #0 is wrong there, as the value is held to 14 before the add and would flicker |

The Forest's plants (`0xDEB220`) are tested at every pass of the ball (`0x10F6560`), so twice a game step at 120. That is an
event and adds nothing a call: the box takes the ball once, and the wait and the count that follow are the court's, which
[run whole](#whole-steps). Nothing is changed there.

Measured on 2026-12-30, off-screen, in the first match of the Mushroom Cup: the scene's clock (+0x7FE0 of the object that
`NRO+0x3ECB310` names through +0x10 and one more pointer) grew by 241 in 4.0 s at `frame-rate-cap` 60 and by 240 in 4.0 s
at 120, where the game drew 480 pictures: its row works. The byte of the gusts was 0 there all along. The menus drew 60 a
second at 120 as well, so nothing in them needs a row. One measurement is left for the rows of that day: with the fire
flower's racket the time from a throw to the ball leaving the court is the same at both.

Measured on 2026-12-30 (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11, off-screen, a tree with uncommitted changes on
b06777d; the first match of the Mushroom Cup from a script, the game's memory read once a picture): a shot starts at the
beginning of a game step. In 30 shots at 120 the ball's phase (+0x40) was 0 on the step of the contact, and in 21 of them it
had been half a game step the step before: `NRO+0x1093B04` clears it, for the ball and for the trial flights the shot is
planned with. The same serve bounced after 54 game steps at 60 and at 120, 8 cm apart; 3 cm of that were there at the
contact, as the toss is seen at twice as many moments. In the same runs all 649 objects kept their far fade at 15, the lawn
did not change and the ball kid did not move. 144 and 165 were not measured.

### Pacing above 60

- **The step's pace.** `realtime`: the step clock's period is 1/N in the match (`step_pace_rate`, `#step-clock`).
  `per-frame`: the runtime writes the step's rate into the int the game's limiter reads (`NRO+0x1799A90`,
  `recomp/versions.py` `FRAME_LIMITERS`) at every step, 60 outside the match, so the game's own rule paces N steps a
  second and, as on the console, the match slows when the PC falls behind.
- **The display.** The 60 Hz slots (`#pacing`) and the presentation's grid (`vk-present.md`) take the step's period:
  `NvnPace.period` and `GfxPresent.period_ns`, 1/N in the match. The game asks for interval 1 in a match; a present
  interval of 2 or more (the policy's steps without a picture) counts the same periods. The presentation's catch-up by
  display refreshes (`latency.md#which-wait-paces-a-frame`, rule 2) needs two refreshes per picture at 60 steps/s.
  At 30 fps a picture covers two steps, so even 60 Hz suffices. At higher step rates a single refresh must fit
  with 0.25 ms to spare ([measurements](#partial-refresh-headroom)). A late picture can go when
  ready, at least one refresh after the last issue. The next one keeps its original deadline. Test
  `present-slot-rate` gives a 30 fps picture a 0.5 ms delay at 60 and 164.55 Hz. The old rule added another
  16.67 ms and expired the next picture. A change of step period also ends eligibility for a pending slot.
- **`realtime` above 60** (`#policy`): when the PC cannot hold the cap the policy chooses a lower rate, one of the menu's or a finer one between them, down to 60, then a picture every 2, 3, 4
steps. Recovery goes at most to the next menu rate at a time, or at once to a rate that was held.

### Measured step rate

Measured 19/12 (the owner's PC while busy with other work: i9-11900K, RTX 5080, driver 621.47, Windows 11; commit
05d5282 plus the uncommitted tree; packet G). qGrass with a recorded pad, `--window 0`,
`per-frame`, the cap turned from 60 to N through the menu's path at step 2400, 98 s of match each:

| N | steps a second | game steps a second |
|---|---|---|
| 80 | 79.93 | 59.96 |
| 90 | 89.96 | 59.98 |
| 96 | 95.92 | 59.94 |
| 120 | 117.75 | 58.9 |
| 144, 160, 165, 192, 240 | 115.2 to 131.8 | 33.0 to 49.0 |

On 19/12 the menu offered 80, 90, 96 and 120 above 60. Above 120 the main thread took 7.6 to 8.7 ms a step on this busy PC (the
step times' median 8.4 to 8.7 ms at 120 and 144, not held to display slots), so those rates did not hold; no fault at
any rate. `realtime` with the cap at 120 and 7 ms more a picture settled at 80 (79.97 steps and 60.0 game steps a
second); with the cap at 240 it climbed to 144 and stayed between 96 and 120, game time held (204 ms given up in 145
s). At 120 against 60: phase 10 44.0 game steps (60: 44), phase 11 46.5 to 47 (46), phase 5 90.5 to 119 (94 to 116);
the game's slow motion 54 game steps in 8 of 11 windows and 56 in 3, 891 to 978 ms (54 in each, 883 to 886 ms); the
human serve's toss 16 to 20 game steps after the press (18 to 22) and its hit 26 after the toss (25). One toss of
about 23 by the second player (the CPU) fell at 120 (none in the runs at 60): not explained.

### Frame delivery at 30 and above 60

2026-12-21, 45822aa plus the working tree, Windows 11, i9-11900K, RTX 5080, NVIDIA 621.47. qGrass, recorded
pad, 2560 × 1440 native DLSS, GTAO, 1280 × 720 window, FIFO, 164.55 Hz, low latency automatic, VRR unknown.
The menu path set 30 at step 2400 and raised the cap at 3600. Step 2401 through 3600 covers 600 pictures.
The table counts actual presenter rows and differences of `shown_ms` in `-vk-frames.tsv`. These times include
host waits. They do not measure scan-out. The runs used the same input, but system load and game events can vary.

| Run | Speed at 30 | Pictures delivered | Expired | Median gap (ms) | Longest gap (ms) |
|---|---|---:|---:|---:|---:|
| fps21base, before | realtime | 595 | 5 | 33.34 | 62.44 |
| fps21fix | realtime | 600 | 0 | 33.34 | 41.83 |
| fps21per | per-frame | 600 | 0 | 33.34 | 36.42 |
| fps21high, before limiting the phase change | realtime | 600 | 0 | 33.34 | 50.31 |
| fps21mkw | realtime | 600 | 0 | 33.34 | 43.69 |
| fps21late | realtime | 600 | 0 | 33.34 | 47.76 |
| fps21idle | realtime | 600 | 0 | 33.34 | 44.64 |

In fps21high the 50.31 ms gap was followed by 15.58 ms. The frame arrived late and the provider added
its usual reserve again. On displays with at least two refreshes per picture, a target less than one picture interval late
now shifts the multi-step picture schedule by at most 0.25 ms. The actual issue still waits for GPU completion.
At step 3600 the menu accepted 240. After 16 steps the policy selected 80, then tried 90 as costs changed.

In fps21mkw with the longer 30 fps history and shorter diagnostic scan, the 99th percentile gap at 30 was
35.32 ms. After changing the cap to 240, 11 consecutive pictures expired (177.48 ms gap) before the policy
fell to 72. With a cost estimate capped at 4.17 ms and 2 ms of margin, a 12 ms completion has missed the
targets at 6.17 and 10.33 ms. The third at 14.50 ms exceeds the bound of 14.33 ms. In `present-slot-rate`
all 16 such frames expired before the fix. All 16 now get a slot at readiness. The exception applies above 60
only after a whole interval of lateness and still respects the previous slot's spacing.

In the repeat fps21late, the 99th percentile gap at 30 was 34.56 ms, with two gaps above 40 ms. The game
ran 60.06 steps/s. After switching to 240, the first 16 steps at 240 had no expiry. The policy selected
72 and later varied from 60 to 96. The whole high-cap window had 2636 deliveries in 2644 steps (76.6 fps),
eight isolated expiries, a longest gap of 35.43 ms and 59.4 equivalent game steps/s. This includes the
initial adjustment. The same input does not guarantee the same system load or rate sequence. Over the run
all 4438 recognised views were evaluated and the replay reported zero skipped graphics or compute commands.

In fps21idle the owner had closed another game. GPU utilisation sampled before launch was 1%.
The same executable and quality settings gave 30.02 fps at 30 (99th percentile gap 35.75 ms).
All subsequent steps remained in the match. The cap changed from 30 to 120 at step 3600 and to 240 at 6600.

| Steps | Cap | Shown fps | Equivalent game steps/s | Expired / replaced | Median GPU work (ms) | Median recording (ms) | Median present to completion (ms) |
|---|---:|---:|---:|---:|---:|---:|---:|
| 3601–6600 | 120 | 78.10 | 59.54 | 3 / 1 | 5.00 | 5.97 | 9.99 |
| 6601–8820 | 240 | 75.68 | 59.35 | 20 / 1 | 4.99 | 5.80 | 9.93 |

The policy tried 120 for 16 steps and then selected 72. At the second change the policy was below its cap,
so it kept the current level and later tried up to 96. The different scenes and rate histories preclude
attributing the difference between rows to the cap. Closing the other game alone did not yield steady 120.
All 6794 recognised views were evaluated.

The upscaler evaluated all 5080 recognised views in fps21fix, and all 3794 in fps21per across all rates.
This checks the path, not perceived sharpness. At a cap of 120 in fps21fix, steps 4097–4789 averaged 118.6
pictures/s with median GPU work 4.39 ms and game GPU waits 0.00 ms. At steps 5270–5344 those numbers were
106.5, 4.60 and 5.39. The median from the game's present to completion rose from 7.40 to 8.64 ms.
For each frame subtract `queued_to_ready_ms` from `present_to_done_ms`. The median time from the game’s call to
the recording timestamp in `record_present` rose from 3.13 to 4.38 ms. From there to completion it rose from
4.05 to 4.15 ms. The replay thread's recording counter per shown picture rose from 3.67 to 4.55 ms.
The waits overlap other work. The first place to profile further is the CPU work before that timestamp.
The windows have different lengths and workloads. They do not isolate a particular function or hardware limit.

In fps21perf at a fixed 120 target (`per-frame`), low latency alternated between auto and off every 1200 steps.
At steps 2402–3599, 3602–4799, 4802–5999 and 6002–6481 the medians of GPU work were 5.32, 4.61, 4.92 and
5.36 ms, and the corresponding times from the game's present to completion were 10.84, 15.62, 9.48 and
11.05 ms (lower middle samples). Both settings missed the budget. Workloads differed between windows.

A separate run before the longer 30 fps check, fps21final, had substantial concurrent CPU load (32 Zig
processes observed). At step 3033 the policy went to 20 and later to 15. It delivered 479 pictures in
the 1200 steps. The automatic policy changed the number of pictures requested. Treat this run separately
from a comparison of the presenter's delivery rate.

### Partial refresh headroom

2026-12-21, Windows 11, i9-11900K, RTX 5080, NVIDIA 621.47, 45822aa plus working tree. Same qGrass
recording, automatic latency, 164.55 Hz FIFO window at 1280 × 720, 2560 × 1440 native DLSS, GTAO,
HD shadows, anisotropic filtering and court lines. The presenter timestamps include host waits.
Test `present-slot-rate` alternates 1 ms late and on-time completions at 120 fps for 16 pictures.
At 164.55 Hz each late picture can use the 2.26 ms before the following one needs a full refresh.
At 120, 122, 100 Hz or unknown refresh, keep the grid for this rate. Tests also cover 30 and 60.

For a controlled overload the menu selected 120 at step 2100 in `per-frame`. Compare the next 2100
steps, all with pictures. This deliberately slows simulation below its intended speed. The counts
refer to the pictures that reached the presenter, excluding expiries and replacements. The two timing
columns at the right use the interval from the game's present call to GPU completion publication.

| Run | Early submit after draws | Steps/s | Shown/s | Expired | Gaps >16.7 ms | Gap p99 ms | Completion p50 / p95 ms |
|---|---:|---:|---:|---:|---:|---:|---:|
| p22a, before | 1500 | 94.09 | 75.18 | 421 | 453 | 23.53 | 10.08 / 11.66 |
| p22b, before | 600 | 89.64 | 74.57 | 352 | 426 | 23.30 | 10.10 / 11.55 |
| p22c, after | 1500 | 84.49 | 84.49 | 0 | 3 | 14.53 | 10.45 / 12.28 |

With 600 draws, 4003 jobs split over the run, versus one in p22a. Earlier submission failed to
improve throughput here. Keep 1500. In p22c shorter gaps came from using more of the pictures
already computed. Simulation throughput was lower. These runs do not establish a CPU speedup.
To isolate the scheduling decision, feed the same recorded `queue-picture` and `gpu` timestamps
from each frame-link table to `vk_present_cost_sample` and `vk_present_slot`. Use the first 100
steps (2001–2100) to warm the cost estimate. For the next 2100, use the 120 fps period and record
each nonzero slot as issued exactly on time. Select the old grid with a 120 Hz refresh argument
(the previous 164.55 Hz rule also set `refresh_ns` to zero), then the recovery path at 164.55 Hz.
There is no swapchain, replacement or host scheduling delay in this calculation. The grid expired
420, 351 and 298 pictures for p22a, p22b and p22c. Recovery expired zero for all three. In the first
trace the 99th percentile scheduled gap fell from 23.10 to 13.31 ms.

The real-time policy is measured separately below.

In `realtime`, the same route switched from 60 to 240 at step 2100. Compare from step 2101 to
the last complete step before shutdown. These are two live samples. Different game events, system load
and decisions by the automatic controller can change the result. Rates are presenter deliveries per
second. Simulation is expressed in equivalent 60 Hz steps per second. Gaps are measured in `shown_ms`.
The 99th percentile uses the nearest sample at zero-based index `round(0.99 * (count - 1))`.

| Run | Seconds | Shown / requested | Shown/s | Simulation | Gaps >20 ms | Gap p95 / p99 / max ms |
|---|---:|---:|---:|---:|---:|---:|
| p22rt0, before | 44.53 | 3512 / 3522 | 78.84 | 59.52 | 11 | 16.66 / 16.87 / 24.50 |
| p22rt1, after | 44.58 | 3830 / 3830 | 85.88 | 59.61 | 5 | 12.63 / 13.94 / 27.35 |

The new run spent most of the window at 80 and 90. It still had a single longer peak.
There were no expired or replaced pictures in the measured window. The totals for the entire process
also include startup, when both runs had replacements. The same 2100-step slice as the fixed-rate test
gave 80.93 and 89.02 deliveries/s, with 4 and 0 expiries respectively.

To check rendering independently, replay the same local `gplayCap` capture for 1800 frames without a window
or overlay, with the same graphics settings, and compare frames 1300 through 1800 every 50 frames.
In p22q0 and p22q1 all 11 PNG files matched byte for byte. Each run recorded 906,943 draws, 5,252
dispatches, 66 early submissions, no skipped graphics or compute commands, 472 views evaluated by DLSS,
473 GTAO composites and all 50,954 moving objects drawn. This checks sampled pictures, not every court or
graphics provider. See [vertex binding](vk-backend.md#banks-and-descriptors) and
[early submission](vk-backend.md#early-submission).

### Runs of steps without a picture

The runs this section names. All on the owner's PC while it was busy with other work (i9-11900K, RTX 5080, NVIDIA
driver 621.47, Windows 11, a 2560x1440 display at 164.55 Hz), the 1.1.1 game, qGrass (a doubles match on grass)
unless said, the pad states of a recorded run given back by step, the upscaler off for pictures. Only counts, steps a
second, game time against real time and pictures are compared between runs; frame times are not. The step logs, shots
and logs stay with the developer (they hold the game's pictures).

| Run | Date, tree | What it showed |
|---|---|---|
| r1, r2, r10 | 19/12, 05d5282 | the game's own limiter: 14 ms more a picture, 53.0 steps a second (slow motion, never recovered); with the game's own skip every 2nd step 55.9 (58 at first, 53 at the end: the fixed slot rule cost a whole period at times); 22 ms with the skip and no slot wait, 52.4 |
| r5, r7 | 19/12, 05d5282 | the limiter's rate at 30: 30.0 steps a second, the score at the same step as at 60 (half speed); at 120 with a picture every 2nd step 119.6 (double speed): the match counts steps |
| r9, r11 | 19/12, 05d5282 | the game's skip from step 1 (no submission): letters missing in the menus (59.2 steps a second); submitting every step and passing only the present and the index swap: all text there (60) |
| packet A, g0, e14 | 19/12, 05d5282 + tree | the step clock and the policy: no cost 59.99 steps a second and 60.0 pictures, 14 ms 59.98 and 30.3, 22 ms 59.96 and 20.3 (`#how-to-test-steps-without-a-picture`); g0, the display wait counted in the busy time: 24.6 ms a step with a picture, 3.9 without, the whole match at a picture every 2 without a cost; e14, mkw-recomp's 8 % margin: 14 ms more, 54.6 steps a second |
| packet C | 19/12, 05d5282 + tree | below 60 by the limiter's rate the match does not keep its speed; at 30 the human serve never connected (the serve swing's countdown counts steps, `#step-counters`) |
| investigation D | 19/12, 05d5282 + tree | what a step carries besides its picture (`#light-replay`); the game's own skip loses glyph uploads (the speech bubble's letters, the speed display blank); with the light replay's rule (runs d2, d3: a picture every 2nd, 3rd step) 59.95 to 60.0 steps a second, 30.0 and 20.0 pictures, one pad read each step, a step without a picture's submission 0.161 and 0.271 ms of GPU against 0.993 and 1.378 ms for the others of the same run, 4.02 M and 5.36 M draws left out, all letters, the big screen and the score digits right; e1 (`realtime`, 14 ms more): 60.0 steps a second, 0.169 against 0.912 ms |
| packet E | 19/12, 05d5282 + tree | the light replay on five courts; the score digits lost their outline with fewer pictures (not the light replay: investigation F) |
| investigation F | 19/12, 05d5282 + tree | the cause of the flat digits: the transient pools' swap passed by (`#the-end-of-a-frame`); after the fix, frames the detector flagged a picture every 2nd / 3rd step / `realtime` with a made-up cost, before and after: grass 23/3, 4/3, 6/8; clay 8/1, 5/5, 5/4; night 21/4, 26/4, 3/3; Waluigi Pinball 45/6, 4/6, 41 (18 ms)/3; Tournament 8/3, 12/3, 31/4 (every one after the fix a menu, scenery or a whole digit fading, by eye in zoomed crops; the runs with a picture every step flag 1 to 5); 59.7 to 60.0 steps a second with validation off, the no-picture job 0.08 to 0.46 ms of GPU against 0.87 to 2.17 ms |
| packet G | 19/12, 05d5282 + tree | the match above 60 (`#measured-step-rate`); t240: from 60 the ladder climbed 2 s a level, 8 s to 120 |
| verification of 2026-12-20 | 20/12, 45822aa + the review's tree | `#measured-after-the-review-of-2026-12-20` |

## What the console does

The driver writes GPU methods; the GPU runs queues in parallel with real dependencies between them; syncs signal when
the GPU passes them; the display scans out at the TV's refresh (60 Hz docked) and returns buffers through the
compositor.

## What we do the same and where we differ

- Same: submission order per queue; handle lifetimes; when the callback for control memory comes; sync
  results and timeouts; present intervals and the slot rule (1/60 s slots, 1/N s in a match at N steps a second:
  `#pacing-above-60`); acquire returning a texture only once it is off screen.
- Different: the callback for command memory comes only without any (`threads.md#asking-for-command-memory-only-once`).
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
| `game-speed` | `MTF_GAME_SPEED` | `realtime` | `realtime`: the runtime's step clock keeps the steps a second (60, or the cap's rate in a match) and, when the PC falls behind, the match's rate steps down and pictures are left out; `per-frame`: the game's own limiter at the step's rate (the step clock at 30, `#per-frame-at-30`), every picture drawn, slow motion when the PC falls behind; a menu row (Display, Sync), live (`#steps-without-a-picture`) |
| `frame-rate-cap` | `MTF_FRAME_RATE_CAP` | 60 | 30 or 60: at most one picture every 2 or every step; above 60 (experimental, the values of the row's list): the match at that many steps a second, a picture each (`#step-rate`); a menu row (Display, Sync), live (`#policy`) |
| `nvn-share` | `MTF_NVN_SHARE` | 1 | finished recordings handed over and lent instead of copied; 0: copied; 2: also compared with a copy (`#the-copies-of-a-recording`) |
| `frames` | `MTF_FRAMES` | 0 | end the run (exit 0) after this many presented frames; 0: no limit |
| `seconds` | `MTF_SECONDS` | 0 | end the run (exit 0) at the first present this many seconds after the start; 0: no limit |

## How to test it

Self-tests (`runtime/tests/test_gfx.c`):

- `gfx-nvn-submit`: a command buffer with command and control memory records `ReportValue` and `CopyBufferToBuffer`;
  nothing happens before the submit; after it, the value is written and the copy landed in a CPU_NO_ACCESS pool; a
  sync never fenced times out at once; fenced, it is already signaled; `Finish` returns; (phase 5a3) two handles that
  fill a control chunk of 32 bytes stay live when the next chunk is added, and are retired when their own chunk is
  added again.
- `gfx-nvn-submit-lifetime` (`nvn-share` 1 and 2): a back end that keeps the streams and reads them later. One handle
  submitted twice is the recording's own bytes; the command buffer records again, calls both recordings, submits two
  handles together, adds its control memory again (every handle retired), records on and is finalized, and every stream
  still reads as submitted; the bytes copied and handed over are counted; blocks let go are used again; in mode 2 a
  byte changed on purpose is found. Then three guest threads record, call a shared recording, submit and give their
  control memory back 60 times each while another thread reads behind them. `nvn-share` 0 lends nothing.
- `present-slot-follow` (`runtime/tests/test_present.c`): `follow` on a made-up clock: the target's formula and
  clamps; a game 20 ms ahead of its slot moved 0.25 ms a present for 50 presents and then to the target, no step more
  than 0.25 ms off the period; a game 3 ms later for good moved later the same way; a late present shown a target
  after it; a period late counted as a new phase; a present whose acquire waited kept on the grid; interval 2 and 0;
  and `fixed` against a frozen copy of the rule before `slot-phase` on 20,000 made-up presents (late, very late,
  interval 0, 1 and 2): the same slots and counts.
- `gfx-nvn-memory-callback`: the callback for command memory comes only when the buffer has none.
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
- The game's 60 Hz is the console's: a TV at another refresh rate is not modelled outside a match above 60.
- `follow` keeps a slot on the grid when the game's acquire of its texture waited. If the game's own clock left its
  presents more than a period before their slots for good (every acquire waiting), `follow` would stay on that phase
  as `fixed` does, until a late present re-phases it. Not seen in the measured runs (their "kept on the grid" counts:
  `#measured-slot-phase`).
- `follow` is not judged: plano-17's pass needs the monitor on and was not run (`#measured-slot-phase`).
- `follow` on a 60 Hz monitor under FIFO: not measured (no such monitor here). There the monitor's vertical blank
  decides, and the slot's phase against it is not known to us.
- `follow` re-phases at a late present, and this game's next presents return to its own clock: the slots then wait
  the lateness over the target for up to about 40 frames (`#measured-slot-phase`).
- Steps without a picture, after the fix of the score digits (`#the-end-of-a-frame`): what is not proven. The game
  was not caught reading the written-over bytes at the digit's own draw: the proof is the pools' log (every context
  pass after such a step began on the buffer just submitted, none with the swap) and the detector (Waluigi Pinball
  with a picture every 2nd step: 31 to 41 flagged in five runs without the swap, 1 to 4 in five with it, all of
  those menus or scenery by eye). The frame index, the deferred queue and the window-index flip also run on such a
  step now, by the same rule and not because a run needed them (the swap alone cured the digits). After the fix, on
  grass, clay, the night court, Waluigi Pinball and the Tournament with a picture every 2nd and 3rd step and with
  `game-speed = realtime` and a made-up cost, 18 runs: every frame the detector flagged is a menu, scenery or a whole
  digit fading in (as in the runs with a picture every step, which flag 1 to 5); the counts are in
  `#runs-of-steps-without-a-picture`.
- The light replay's limits (`#light-replay`): a copy out of a stale texture, a buffer written by a dispatch left
  out, the first picture of the stage load's loop. None showed in the runs, which do not prove their absence.
- Not run with steps without a picture: split screen (no route reaches it), the Adventure and its cutscenes, the
  missions, online play, `MTF_DIAG_DRAW_SKIP=4` (the policy's slowest interval), a GPU other than the RTX 5080.
- The step clock's debt sits at about 3 periods once the display paces the steps (60 steps a second, mean debt 46 ms:
  the game waits for its picture's slot, not for the clock), which leaves about a period to absorb a slow step before
  game time is given up. The policy's thresholds, the cost of a failed step down, sound at 30 pictures, VRR and the
  upscalers at 30 are not judged: they need a quiet machine. The rules changed on 2026-12-20 (a policy outside the
  match, the step down from 3 or 4 on kept game time, one step's part of the lost time capped) were checked on made-up
  step times only (`step-policy-rules`), not in the game.
- Above 60 (`#step-rate`): what the census did not reach may still count steps (objects on the heap: the camera,
  effects, the HUD, sound); the two random generators draw twice a game step at 120; phase 11 lasts 0.5 to 1 game
  step longer at 120 (8 to 17 ms); one toss fell at 120 in about 23 (not explained); rates above 120, sound, frame
  times and smoothness with confirmed VRR were not judged (a quiet machine). On the 164.55 Hz monitor with FIFO and VRR
  not confirmed, 120 pictures a second cannot be evenly spaced.

## Code files

`runtime/gfx/nvn/nvn_cmd.h`, `nvn_cmd_sig.inc`, `nvn_cmdrec.c`, `nvn_cmdbuf.c/.h`, `nvn_stream.c/.h` (who holds a recording's bytes), `nvn_queue.c`, `nvn_sync.c`,
`nvn_window.c`, `nvn_pace.c/.h` (the slots, `slot-phase`, the present after steps without a picture), `nvn_work.h`;
`runtime/app/frames.c/.h`; `runtime/core/base/draw_skip.c/.h` (each step's picture, where a present ends it),
`step_settings.c/.h` (game-speed and frame-rate-cap), `step_limiter.c/.h` (the limiter hook and its pure core),
`step_pace.c/.h` (the step clock), `step_policy.c/.h` (the interval), `draw_skip_diag.c/.h` (the diagnostic),
`guest_watch.c/.h` and `pad_trace.c/.h` (its watched bytes and pad record), `step_rate.c/.h` (the step rate, the match
signal, the game steps a step begins); `runtime/gfx/vk/vk_light_rule.c/.h` (the light replay's rule), `vk_light.c/.h`
(the rule on the replay's commands), `vk_light_census.c/.h` (its census); `recomp/versions.py` (`DRAW_SKIP_SITES`,
`FRAME_LIMITERS`, `STEP_SCALE_SITES`, `STEP_TICK_SITES`, `STEP_TICK_BYPASSES`) and `recomp/sites.py` (their checks and
what each row emits); `runtime/tests/test_gfx.c`, `runtime/tests/test_present.c`,
`runtime/tests/test_step.c`, `runtime/tests/test_light.c`.
