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

Recording marks commands whose parameters are already final. Each handle tracks deferred arrays and
command-buffer fences, including those copied or called from another handle. A single finished stream
with neither flag can be borrowed under the work lock for the duration of `submit`. Vulkan still copies it
into its asynchronous job. A ready handle in a longer submission is copied as a block. For a mixed
handle, only records with deferred bytes are expanded and their final partial word is padded with zeros.
Every submission reads those bytes again. The final sync walk is required only if some handle recorded a
fence. The value attached to it, waits, ordering and the lifetime of the asynchronous copy are unchanged.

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
(`notes/plano-31-fps-dinamico.md` sections 1-2). A step without a picture runs the step whole and shows nothing.

- **Where each step is decided.** The generator calls `draw_skip_point` at `NRO+0x11F8748` of the game's frame
  function (`recomp/versions.py` `DRAW_SKIP_SITES`), after the wait for the previous step's submit jobs and before
  this step's. A step without a picture sets `rt_draw_skip`, and at the frame's end the generated code takes it from
  `0x11F9784` straight to `0x11F98D4`: past the present and what belongs to it (`#the-end-of-a-frame`). Everything
  else runs, the submissions included: skipping them (the game's own path at its four submit tests) lost the glyph
  uploads made in such a step, and menu text lost letters (plano-31 r9 against r11). The generator refuses a bypass
  that does not start at a plain instruction and come back right after a call (the acquire's), gives the edge to the
  plans of the flags and of the registers kept in locals, and the manifest must count 2 sites.
- **How many.** One picture every `interval` steps (`runtime/core/base/draw_skip.c`). `game-speed = per-frame` (the
  default): the interval is the frame-rate cap's (60: 1, 30: 2) and the game's own limiter paces the steps (slow
  motion when the PC falls behind, as on the console). `game-speed = realtime`: the runtime's step clock replaces the
  game's limiter (`#step-clock`) and the policy (`#policy`) moves the interval between the cap's and 4. Both settings
  apply live.
- **Counts.** The end of the run logs `steps: N, M without a picture, K ended by a present`: K steps whose "no
  picture" a present ended (`#the-scope-of-no-picture`).

### Light replay

A step without a picture is replayed light: the replay leaves out the work the next picture draws again, so the step
costs the GPU almost nothing. It is on whenever a step has no picture, whatever set the interval (`frame-rate-cap =
30`, the policy of `realtime`); `per-frame` at 60 has no such step and replays as before. The rule is
`runtime/gfx/vk/vk_light_rule.c` (pure, self-tested), applied to the replay's commands by `vk_light.c`; submissions
carry their step and whether it shows a picture (`GfxSubmit.step`, `.no_picture`, set in `nvn_queue.c`).

What a step's commands hold besides its picture (measured, plano-31 investigation D):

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
texture did not: the HUD's score digits came out flat, smaller and cut (`docs/dev/symptoms.md`; plano-31, "Registro
da investigação F").

### The scope of no picture

The stage load presents about 47 pictures inside one step through a loop of its own, which passes neither the decision
point nor the bypass. A present in a step without a picture ends that step's "no picture" (`draw_skip_presented`,
`rt_draw_skip` cleared): what is submitted after it is replayed whole, the loop's next pictures are drawn, and the
step counts as a step with a picture for the policy. Only the loop's first picture can miss draws the replay left out
before it.

### Step clock

`game-speed = realtime`: the game's frame limiter (`NRO+0x1261AB8`, `recomp/versions.py` `FRAME_LIMITERS`) returns at
its entry and `frame_limiter_step` paces the step instead (`runtime/core/base/step_pace.c`). The game's limiter
forgives under one period of lateness and loses the rest (run r10: 52.4 steps a second with a 22 ms picture every
other step). The step clock keeps absolute due times 1/60 s apart (1/N in a match at N steps a second, `#step-rate`;
a change of rate starts the due times again from the last step): a late step lets the next ones run without waiting
until they are due again, up to 4 periods behind (Longshot's floor of 15 pictures a second, the number only); past
that the time is given up, as the game gives it up. A step 250 ms after the one before (a load, a held window) starts
the clock again. Its wait gives the core up as the game's `SleepThread` does. `per-frame` leaves the game's limiter as
it is; its state (last tick, kept fraction) is the game's own, and coming back from `realtime` it finds itself late
once and starts over.

### Policy

`realtime` only (`runtime/core/base/step_policy.c`): a ladder of levels, each a rate and the steps a picture. With the
cap at 30 or 60: 60 steps a second and a picture every 1 (30: 2) to 4 steps. With the cap above 60 (`#step-rate`):
first the cap's rate and each lower rate of the menu above 60, a picture every step, then the levels of 60. The policy
moves along it from each step's busy time: from the clock letting the step go to the next limiter, the clock's wait and
the game's wait for the display (`AcquireTexture`, until its picture's slot) left out. Counted in, a step with a picture measured 24.6 ms at one picture
every 2 steps and the policy never came back to 60 on a PC that holds it (plano-31 run g0). The rules and numbers are
mkw-recomp's `fps_auto.c` (MIT, `THIRD_PARTY_NOTICES.md`) on this game's ladder:

- on to the next level (fewer pictures) when game time is being lost (the last 60 steps took more than 4 % past their
  game time) and the median cycle of the last 8 pictures (a step with a picture and the steps without) is past its
  periods at the level's rate (mkw-recomp's 8 % margin left a 14 ms made-up cost in slow motion: 18.1 ms steps, 54.6 a
  second);
- back a level when the median cycle of the last 2 s fits the level before's (its interval at its rate) with 15 % to
  spare; at 60 with a picture every 3 or 4 steps also after a second in which the clock owed nothing;
- after a move on, none back for 5 s; a move on within 5 s of one back doubles that wait, up to 60 s (the seconds
  counted in steps of the level's rate);
- above 60, the steps at 60 outside the match are not fed to the policy: they say nothing of what the match costs;
- a new cap (the start, or the row changed live) puts a policy at the top of its ladder at the new ladder's top (from
  60 the climb took 2 s a level, 8 s to 120: run t240); a policy lower down keeps its level, the PC being behind;
- a stall (a step past 133 ms, twice what 4 steps hold: a shader built, a load) after steps that fit does not count,
  up to 20 s of them;
- never fewer steps per picture than the cap's (`frame-rate-cap = 30`: at least 2).

The thresholds are starting points: tuning them needs a quiet machine (`#known-problems`).

### Pacing after steps without a picture

A present that follows steps without a picture is placed by `nvn_pace_after_skip` (`runtime/gfx/nvn/nvn_pace.c`) in
either `slot-phase`: on time, its slot on the grid; late, a target after the present (follow's target), the phase from
then on. The fixed rule would hold a late picture to the slot after, and the step would cost a whole period more
(plano-31 r2). The grid is the game's present interval: the game itself asks for 2 about 1 to 2 s after pictures come
every 2 steps, 3 at every 3, and 1 again after the policy comes back (the log's `nvn: window: present interval`);
until then a present after skipped steps is late on the old grid and shown a target after it.

### Temporal data across steps without a picture

The upscaler's camera and the objects' motion come from the draws of steps with a picture: the motion of the next
picture spans the steps since the last one. The camera cut thresholds (`runtime/gfx/temporal/cut.c`,
`camera_cut_steps`) grow with the steps between the two poses (1 to 4: speed, turn, zoom, near and far planes, the
projection); `vk_scene.c` passes the steps between its evaluations, 1 for a gap past 4 (no picture interval).

### Diagnostics of steps without a picture

Environment variables, read once (`runtime/core/base/draw_skip_diag.c`, `runtime/gfx/vk/vk_light.c`); not rows of the
settings table: the made-up cost sleeps inside the game's present and the forced pattern overrides the policy. They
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
| `MTF_DIAG_STEP_LOG=path` | a row a step: host ns, picture, interval, the clock's debt, the step before's busy time as the policy saw it, pad reads (with `--frame-link 1`), the step's worth in 64ths of a 1/60 s step (`#step-rate`), watched bytes, the game's presents before the step, the step's rate, whether it is in the match (`#the-match-signal`) and the game steps it begins (`rt_step_tick`) |
| `MTF_DIAG_WATCH=item,...` | guest bytes written to the step log, at most 4,096 in all; an item is `hexaddr[>hexoff...]:len`, each `>` reading the 64-bit pointer so far and adding the offset; an address not mapped writes `-` |
| `MTF_DIAG_DUMP=path;lo-hi;item,...` | the same items in binary, a record a step from step lo to hi (u64 step, then per item a mapped byte and its bytes): a census of the game's counters |
| `MTF_DIAG_PRESENT_INTERVAL=N` | every present asks for N display periods |
| `MTF_DIAG_PAD_RECORD=path`, `MTF_DIAG_PAD_REPLAY=path` | the pad states by step and order, recorded or given back (with `--frame-link 1`) |
| `MTF_DIAG_SPEED_FLIP=N` | from step `_FROM`, every N steps, `game-speed` turned to its other value through the menu's own path (saved, applied live) |
| `MTF_DIAG_CAP_FLIP=N[:V]` | the same for `frame-rate-cap`, between 60 and V (default 30; a value above 60 from the row's list: the match's rate) |
| `MTF_DIAG_LIGHT=0` | steps without a picture replayed whole: the first check of a picture wrong only with fewer pictures (`#light-replay`) |
| `MTF_DIAG_LIGHT_LOG=path` | the light replay's census: a row a step (jobs, draws and what was left out or kept, clears, dispatches, uploads, copies and those out of a stale texture, reports, reads by draws that ran of a texture whose last write was left out, the first 32 targets drawn, each with its steps in a row before, its draws and those left out); the log names once each compute program, each texture copied into a buffer, each program and texture for which a dispatch was left out, and each texture such a draw read |

### How to test steps without a picture

Self-tests: `step-clock`, `step-policy`, `step-after-skip`, `step-rate`, `step-match` (the game steps a step begins at
60, 90 and 120, the match signal, the step clock and the display slots at 120), `step-ladder` (the policy's ladder for a
cap of 120: its levels, holding 120, settling lower under a cost, coming back, a cap changed live)
(`runtime/tests/test_step.c`);
`light-window`, `light-draws`, `light-dispatch`, `light-scope` (`runtime/tests/test_light.c`: the 16-step window, the
draws and clears a step without a picture runs, the textures a dispatch may read, the cap set to 30 through the menu's
path and a present ending a step's "no picture"); `gfx-camera-cut-steps` (`runtime/tests/test_camera_math.c`);
`DrawSkipSitesTests` in `tests/test_gen.py` (the decision point and the bypass on one build only, a bypass that is
not the present stretch refused, the registers' plan seeing the bypass, the frame index and the pools' swap outside
it, the frame limiter returning at its entry and given its rate's int); `StepScaleSitesTests` (the float's two
stores scaled, a site that is no float store refused); `StepTickTests` (a counter moved by 0 on a step that begins no
game step, a site that is no add or sub refused, a bypass's leave and rejoin rules, the registers' plan seeing it).

In the game (qGrass with the pad states of a recorded run given back by step): a picture every second step from step
1 with `MTF_DIAG_DRAW_SKIP=2` and the shots of the racket choice, the players' introduction and the match (all letters
there; the HUD's score digits with their white and black outline and their stripes in zoomed crops of the two lower
corners, the first thing to look at after a change to `DRAW_SKIP_SITES`); `MTF_GAME_SPEED=realtime` with `MTF_DIAG_DRAW_COST_MS=14` and `22` from the match on, and the step log's steps
per real second; `MTF_DIAG_SPEED_FLIP=600` with the cost for the live switch both ways.

Measured 19/12 (the owner's PC while busy with other work: RTX 5080, driver 621.47, Windows 11; commit 05d5282 plus
the uncommitted tree; plano-31 log), from step 1500, 73.7 s of match: no cost 59.99 steps a second and 60.0 pictures;
14 ms 59.98 and 30.3; 22 ms 59.96 and 20.3 (`per-frame` with 14 ms: 54.6 steps a second). One pad read every step,
with a picture or not. With 14 ms, 2,100 pictures from 30 s all 2 periods apart.

### Step rate

`frame-rate-cap` above 60 (experimental, plano-31 packet G): in a match the game runs N steps a second, N the cap, each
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
  What the game counts in steps counts these instead (`#step-counters`). The running sum starts again at each change of
  rate, so the first step at a new rate begins a game step.
- **The cap's values.** 30 and 60 as before; above 60 the values the menu lists (`frame-rate-cap`'s row in
  `cfg_table.toml`, the one list `draw_skip.c` and the policy read): those measured to hold (`#measured-step-rate`).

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
step (`recomp/versions.py` `STEP_TICK_SITES`, 27 sites), or passes a stretch by on such a step when the count has an
effect besides itself (`STEP_TICK_BYPASSES`, 2); the manifest counts both. At 60 every step begins a game step and the
game's instruction runs.

| Where | What | Why it is a step counter |
|---|---|---|
| `NRO+0x10187E0` (6) | the match state's step counts +0x300 and +0x910, countdowns +0xF78, +0xA40 and +0xFF0, the count +0x10F8 | the census: twice a game step at 120 |
| `NRO+0x104C0E0` (5) | each player's +0x118, the serve swing's countdown +0x100 (130 at the toss, the swing at 92), +0x2E4, +0x2E6 | the census; the serve at 30 never connected (plano-31 packet C) |
| `NRO+0x103B37C` (1) | the steps in the current phase (`NRO+0x3E2A168`) | the match machine's code |
| `NRO+0x103BF60` (10) | the phases' own counts and countdowns (phase 6 to 39, 7 to 179, 8 and 11: `NRO+0x3E2A158` up and `NRO+0x17995E0` down) | the match machine's code |
| `NRO+0x1063BC0` (4) | the match step's countdown +0x1044 and the ramp +0x1046 it starts (read as `min(1, v/60)` and `v/30`), each player's +0x7E (to 999) | twice a game step at 120 (+0x1046); the code (+0x7E) |
| `NRO+0x11FA2E0` (1) | the game's "run N steps" wait (398 callers): its loop's count | the code |
| bypass `0x1018B50` to `0x1018FA8` | the game's slow motion: its speed byte's ramp (-8 a step under a countdown, -1 a step to 28, then 20, +1 a step back) | the ramp took the same steps at any rate |
| bypass `0x1016534` to `0x1016574` | the wipe between points (`NRO+0x10164F4`): the frame of its animation, +1 a step, and the call made at frame 5 | phase 10 took 44 steps at any rate |

The census and its reach: a static list of the read, add or sub of 1, write of one field (1,078 sites in the game's
code, 155 reachable by direct calls from the match machine); a dump of the match's static block (its state, the four
players) and the two balls every step of a match at 60 and at 120, the integer fields that move by 1 a step and twice as
often per game step at 120; the phases' lengths in game time. 36 float fields move 1.0 a step at 60 and 0.5 at 120:
timers summed from the game-speed float, already right. Not covered: objects on the heap (the camera, effects, the HUD,
sound), counters written through another register than they were read with (the wipe's frame was found by its
phase's length, not by the list), code reached through virtual calls.

What still counts steps (not changed):

- **The two random generators.** The xorshift (`NRO+0x1799960`, one draw a pass of the "run N steps" loop and of the
  frame function) and the match's (state +0x304) draw once a step: twice a game step at 120. Each draw has the same
  distribution; a caller that draws every step for a chance a step would come out twice as often in game time. None was
  found and none is ruled out. Gating them would hand two draws of one step the same number.
- Whatever the census did not reach (above).

### Pacing above 60

- **The step's pace.** `realtime`: the step clock's period is 1/N in the match (`step_pace_rate`, `#step-clock`).
  `per-frame`: the runtime writes the step's rate into the int the game's limiter reads (`NRO+0x1799A90`,
  `recomp/versions.py` `FRAME_LIMITERS`) at every step, 60 outside the match, so the game's own rule paces N steps a
  second and, as on the console, the match slows when the PC falls behind.
- **The display.** The 60 Hz slots (`#pacing`) and the presentation's grid (`vk-present.md`) take the step's period:
  `NvnPace.period` and `GfxPresent.period_ns`, 1/N in the match. The game asks for interval 1 in a match; a present
  interval of 2 or more (the policy's steps without a picture) counts the same periods.
- **`realtime` above 60** (`#policy`): when the PC cannot hold the cap the policy steps down to the next lower rate of
  the menu, then 60, then a picture every 2, 3, 4 steps, and back up by the same ladder.

### Measured step rate

Measured 19/12 (the owner's PC while busy with other work: i9-11900K, RTX 5080, driver 621.47, Windows 11; commit
05d5282 plus the uncommitted tree; plano-31, "Registro do pacote G"). qGrass with a recorded pad, `--window 0`,
`per-frame`, the cap turned from 60 to N through the menu's path at step 2400, 98 s of match each:

| N | steps a second | game steps a second |
|---|---|---|
| 80 | 79.93 | 59.96 |
| 90 | 89.96 | 59.98 |
| 96 | 95.92 | 59.94 |
| 120 | 117.75 | 58.9 |
| 144, 160, 165, 192, 240 | 115.2 to 131.8 | 33.0 to 49.0 |

80, 90, 96 and 120 are the menu's values. Above 120 the main thread took 7.6 to 8.7 ms a step on this busy PC (the
step times' median 8.4 to 8.7 ms at 120 and 144, not held to display slots), so those rates did not hold; no fault at
any rate. `realtime` with the cap at 120 and 7 ms more a picture settled at 80 (79.97 steps and 60.0 game steps a
second); with the cap at 240 it climbed to 144 and stayed between 96 and 120, game time held (204 ms given up in 145
s). At 120 against 60: phase 10 44.0 game steps (60: 44), phase 11 46.5 to 47 (46), phase 5 90.5 to 119 (94 to 116);
the game's slow motion 54 game steps in 8 of 11 windows and 56 in 3, 891 to 978 ms (54 in each, 883 to 886 ms); the
human serve's toss 16 to 20 game steps after the press (18 to 22) and its hit 26 after the toss (25). One toss of
about 23 by the second player (the CPU) fell at 120 (none in the runs at 60): not explained.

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
| `game-speed` | `MTF_GAME_SPEED` | `per-frame` | `realtime`: the runtime's step clock keeps the steps a second (60, or the cap's rate in a match) and, when the PC falls behind, the match's rate steps down and pictures are left out; `per-frame`: the game's own limiter at the step's rate, every picture drawn, slow motion when the PC falls behind; a menu row (Display, Sync), live (`#steps-without-a-picture`) |
| `frame-rate-cap` | `MTF_FRAME_RATE_CAP` | 60 | 30 or 60: at most one picture every 2 or every step; above 60 (experimental, the values of the row's list): the match at that many steps a second, a picture each (`#step-rate`); a menu row (Display, Sync), live (`#policy`) |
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
- Steps without a picture, after the fix of the score digits (`#the-end-of-a-frame`): what is not proven. The game
  was not caught reading the written-over bytes at the digit's own draw: the proof is the pools' log (every context
  pass after such a step began on the buffer just submitted, none with the swap) and the detector (Waluigi Pinball
  with a picture every 2nd step: 31 to 41 flagged in five runs without the swap, 1 to 4 in five with it, all of
  those menus or scenery by eye). The frame index, the deferred queue and the window-index flip also run on such a
  step now, by the same rule and not because a run needed them (the swap alone cured the digits). After the fix, on
  grass, clay, the night court, Waluigi Pinball and the Tournament with a picture every 2nd and 3rd step and with
  `game-speed = realtime` and a made-up cost, 18 runs: every frame the detector flagged is a menu, scenery or a whole
  digit fading in (as in the runs with a picture every step, which flag 1 to 5); plano-31, "Registro da investigação
  F", has the table.
- The light replay's limits (`#light-replay`): a copy out of a stale texture, a buffer written by a dispatch left
  out, the first picture of the stage load's loop. None showed in the runs, which do not prove their absence.
- Not run with steps without a picture: split screen (no route reaches it), the Adventure and its cutscenes, the
  missions, online play, `MTF_DIAG_DRAW_SKIP=4` (the policy's slowest interval), a GPU other than the RTX 5080.
- The step clock's debt sits at about 3 periods once the display paces the steps (60 steps a second, mean debt 46 ms:
  the game waits for its picture's slot, not for the clock), which leaves about a period to absorb a slow step before
  game time is given up. The policy's thresholds, the cost of a failed step down, sound at 30 pictures, VRR and the
  upscalers at 30 are not judged: they need a quiet machine.
- Above 60 (`#step-rate`): what the census did not reach may still count steps (objects on the heap: the camera,
  effects, the HUD, sound); the two random generators draw twice a game step at 120; phase 11 lasts 0.5 to 1 game
  step longer at 120 (8 to 17 ms); one toss fell at 120 in about 23 (not explained); rates above 120, sound, frame
  times and smoothness with confirmed VRR were not judged (a quiet machine). On the 164.55 Hz monitor with FIFO and VRR
  not confirmed, 120 pictures a second cannot be evenly spaced.

## Code files

`runtime/gfx/nvn/nvn_cmd.h`, `nvn_cmd_sig.inc`, `nvn_cmdrec.c`, `nvn_cmdbuf.c/.h`, `nvn_queue.c`, `nvn_sync.c`,
`nvn_window.c`, `nvn_pace.c/.h` (the slots, `slot-phase`, the present after steps without a picture), `nvn_work.h`;
`runtime/app/frames.c/.h`; `runtime/core/base/draw_skip.c/.h` (each step's picture, the settings, the limiter hook),
`step_pace.c/.h` (the step clock), `step_policy.c/.h` (the interval), `draw_skip_diag.c/.h` (the diagnostic),
`step_rate.c/.h` (the step rate, the match signal, the game steps a step begins); `runtime/gfx/vk/vk_light_rule.c/.h` (the light replay's rule),
`vk_light.c/.h` (the rule on the replay's commands, its census); `recomp/versions.py`
(`DRAW_SKIP_SITES`, `FRAME_LIMITERS`, `STEP_SCALE_SITES`, `STEP_TICK_SITES`, `STEP_TICK_BYPASSES`); `runtime/tests/test_gfx.c`, `runtime/tests/test_present.c`,
`runtime/tests/test_step.c`, `runtime/tests/test_light.c`.
