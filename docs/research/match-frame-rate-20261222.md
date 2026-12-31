# The match's frame rate, 22 December 2026

What limited the match at 30, 60 and above, what changed and what was tried and left out.

All runs: Windows 11, i9-11900K, RTX 5080, NVIDIA 621.47, 329e9b9 plus the working tree, the tournament match on
grass, a 1280 × 720 window, FIFO on a 164.55 Hz display, the owner's graphics settings, no controller, no audio. One
run at a time. Another developer tool was open. Windows of 6 s from 88 s after the first picture; times are the
present thread's (`shown_ms` in `-vk-frames.tsv`), not scan-out. AMD, Intel and Linux: not tested.

## Results

| Cap | Speed | Before | After |
|---|---|---|---|
| 240 | per-frame | 97.6 to 99.0 fps, 99th percentile gap about 12 ms | 151.8 to 162.7 fps, 7.5 to 12.1 ms |
| 240 | realtime | settled at 80 (an earlier session) | 138.0 to 144.0 fps, the policy at 144 with one try at 160 |
| 60 | per-frame | 60 fps, present to GPU completion 8.3 to 8.6 ms | 60 fps, 6.2 ms |
| 30 | per-frame | 29.8 fps, median gap 31.8 ms, 99th percentile 45.2 to 47.7 ms | 30.0 fps, 33.3 ms, 33.7 ms |

## Above 60: the game waited for the GPU

The game's fence for a picture was reached when the GPU finished it, so the CPU's work on the next picture and the
GPU's on this one took turns: 6 ms of the game's wait in a 10 ms picture. Two changes:

- [Early submission](../dev/reference/vk-backend.md#early-submission): a job goes to the GPU in parts of 60 draws
  while the rest is recorded.
- [Frame overlap](../dev/reference/vk-backend.md#frame-overlap): the fence is reached at submission when the job no
  longer needs the game's memory. The game's wait fell to 2.3 ms. The game is at most one picture ahead.

The idea of releasing the game before the GPU is done is mkw-recomp's (MIT, 7afc6186). The code is ours.

In the last window of the runs at 240 the time from present to completion rises from 7.7 to about 10.3 ms while the
GPU's work falls to 4.2 ms: the match had reached the display's rate and its pictures queued (next section).

## A cap above the display

The figures at 240 above are pictures a second, not the match's speed: each step was worth 60/240 of a game step, so at
150 to 164 a second with `per-frame` the match ran at 63 to 69 % of its speed. V-Sync on this display allows no more
than 164.55. The match's rate is now
[at most the display's](../dev/reference/frame-pipeline.md#the-displays-limit). Cap 240, `per-frame`, V-Sync, medians of
windows of 8 s from 88 s:

| Run | fps | Match speed | Present to GPU completion |
|---|---|---|---|
| no limit | 164.4 to 164.6 | 69 % | 10.7 to 11.2 ms |
| no limit, `--present-mode immediate` | 152.0 to 175.7 | 63 to 73 % | 7.1 to 7.8 ms |
| limit 164, run 1 | 141.2, 149.7, 162.9 | 86 to 99 % | 6.3 to 7.6 ms |
| limit 164, run 2 | 113.5, 136.3, 158.9 | 69 to 97 % | 6.9 to 8.0 ms |
| limit 164, run 3 | 163.4 to 164.0 | 100 % | 6.3 to 6.7 ms |
| cap 144, two runs | 143.6 to 144.0 | 100 % | 6.8 to 7.5 ms |

In the slower runs recording a job took 6 ms, the whole of a picture's time at 164: this PC holds 144 and only
sometimes 164. `realtime` steps the rate down instead of slowing the match.

## The recorder thread

The Vulkan calls of the replay moved to a thread of their own ([how](../dev/reference/vk-backend.md#the-recorder-thread),
option `vk-recorder`, on by default). About 23 % of the replay thread's time was the driver recording commands. Same
PC (i9-11900K, RTX 5080, 621.47, Windows 11), 329e9b9 plus the working tree, the tournament match at 1280 x 720,
cap 165, `per-frame`, seconds 88 to 94 and 94 to 100, one run a row unless said:

| Processors the game had | Without it, shown fps | With it, shown fps |
|---|---|---|
| all, the PC 34 % busy | 116.6 / 113.2 | 164.0 / 164.0 |
| 8 logical (4 cores) | 141.5 / 143.6 | 163.5 / 164.0 |
| 4 logical (2 cores) | 111.2 / 111.8 | 106.7 / 110.3 |
| 8 logical, 8 busy processes on the same ones | 57.0 / 56.4 | 65.2 / 28.2, then 55.3 / 56.1 |

So it gains where a core is free and gives nothing where none is. With every core taken one of two runs fell to 28 fps
for six seconds, and one earlier run with an unlogged load fell to 31 to 34: the replay waits for a thread that lost its
core. Solved since: [every core busy](#every-core-busy). Not tested: AMD, Intel, Linux.

## Every core busy

The same match, 8 logical processors with 8 busy processes of normal priority on them, cap 165, `per-frame`, shown fps
of 6 s windows from second 88, one run a row:

| Above normal | fps |
|---|---|
| nothing | 164, 105, 73, 72 |
| the drawing threads only | 164, 160, 147, 94, 89 |
| the whole process | 164, 156, 151, 152 |
| nothing, the busy processes above normal too | 43, 26, 31, 30 |
| the drawing threads, the same | 66, 76, 63, 64, 66 |
| the whole process, the same | 113, 107, 121, 125 |

The finished option, same load: `cpu-priority always` 156, 162, 163, 150; `normal` 60, 60, 68, 71. The pictures of the
`always` run were right. With the machine otherwise idle there is nothing to gain. Kept: the whole process above normal
while its window has the focus (`../dev/reference/threads.md#the-process-priority`).

## At 30: two clocks

The game's limiter times each step from the one before and forgives less than one period. The step that waits for its
picture's display slot is late, the next ones move with it, and the limiter's phase drifted through the display's:
the presents came 24 to 48 ms apart although the slots were 33.3 ms apart. The old settings of the two changes above
gave the same. `game-speed = realtime` did not have the problem, because the runtime's step clock paces it. With a cap
of 30 `per-frame` now uses that clock too, [without the policies](../dev/reference/frame-pipeline.md#per-frame-at-30).

## Tried and left out

- **Closing the game's pages until the GPU is done**, to catch an early read of a result: the GPU was lost after ten
  seconds in `gfx-vk-replay-pools-lazy` when a closed page belonged to a pool the driver had imported.
- **Polling before a wait sleeps** (SavageWindRecomp's idea, 4eb89bd): 30 µs on address waits, 150 to 151 fps against
  152 to 163. Removed.
- **`--vk-pools import`** on this card: 29.6 fps, 30 ms of GPU work a picture, as every read crosses the bus. `auto`
  keeps the mirror on a discrete GPU.

## Pictures

60 consecutive pictures of the serve with overlap on and off, compared by brightness and by what differs from both
neighbours: the mean moves at most 0.04 of 255 from one picture to the next in both, and the difference is the same
(median 0.091). One court, one camera.
