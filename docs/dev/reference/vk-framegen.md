# Frame generation

## What it is

Pictures made between the game's last two and shown at even times, so a game at 60 pictures a second fills a 120 Hz
display and one at 30 looks like 60 or 120. The motion comes from the pictures themselves (optical flow), so it works on
every screen of the game and on any Vulkan 1.3 GPU. It is optional and off by default: the console does not do it.
Vendor engines (DLSS Frame Generation, FSR 3) are not part of it.

## How it works

Everything runs on the present thread and the GPU, after the game's picture is complete and before the overlay
(`runtime/gfx/vk/vk_framegen.c`, `vk_present.c`'s `generate`, `compose`, `flip_group`). For each picture of the game:

1. The picture is copied into one of two images of the generator (the frame image goes back to the replay thread) and
   reduced to a luma pyramid: full size, a quarter, a sixteenth.
2. Block search from the coarsest level to the finest, one vector per 16x16 pixels (32x32 at the sixteenth): within 8
   texels at a sixteenth (128 pixels), 3 at a quarter, 2 at full size with the fraction of a pixel. Each level starts
   from the one before and ends in a 3x3 median, which replaces a lone wrong match by its neighbours' motion. A small
   cost for leaving the start keeps flat areas smooth.
3. Each picture between the two, at `t = k / n`: a pixel tries the vectors around it and no motion, and keeps the
   candidate whose two samples agree best, so the scoreboard stays still over a moving court. Where none agrees
   (something appears or disappears) it takes the nearer picture's sample alone and shows no double image.

The commands are submitted and waited for, then all the pictures of the game frame (the made ones and the game's own) are
drawn to swapchain images of their own in one submission. Their transfers cannot then queue behind the game's next
frame on the GPU. The overlay is drawn on each after the generation: the menu and the monitor are never warped.

### How many

`framegen` = `auto`, 2, 3 or 4 is the most pictures per game frame, the game's included. What is shown is at most what
the display's refresh rate holds at the game's rate (2 % over, so 60 on 119.88 Hz counts as 2) and what the swapchain has
images for (`vk_fg_factor`). A lower number applies at once. A higher one waits for 30 frames that all allow it, so a
game near the limit does not switch on and off. The game's rate is the median of its last five present intervals, and no
faster than the one it was asked for (`vk_fg_steady`): at 82 on 164.55 Hz a median 2 % early would leave no room, and
most of a match went by without made pictures (2026-12-23).
When the display cannot hold a second picture (60 on 60 Hz, 85 on 164.55 Hz) none is made and nothing is spent.
With an unknown refresh rate `auto` is 2.

### The game's rate

A made picture needs a refresh of its own. A match at the display's rate leaves none, so with a high `frame-rate-cap`
frame generation did nothing in matches and said nothing (2026-12-23: cap 165 on 164.55 Hz, 110 to 164 fps, pictures
made only where the game ran at 60). So while it is on, the match runs at most at the display's rate over the factor
(`step_settings_framegen`, `step_settings_share`): 82 on 164.55 Hz, 120 on 240 Hz with `auto` or 2, 80 with 3, 60 with 4.
`auto` counts as 2 here, the most real pictures that still leave room; it makes more where the game is slower. The rate
is never under 60: a factor that does not fit there gives way to the next lower one (3 and 4 on 164.55 Hz: 2, at 82).
A display that has no room even at 60 (100 Hz), a GPU without what the generator needs, and a cap of 60 or 30 change
nothing. The present thread tells `step_settings.c` at each picture, so a change in the menu applies at once.

### When the GPU has no time

`auto` only (`vk_fg_fit.c`; a number chosen by the player is kept). On a GPU at its limit the made pictures make the game
late, its interval grows, more refreshes fit in it and `auto` would make more still. So the game comes first: when it
loses more than 24 ms in about two seconds and five of the last eight frames were late, no picture is made for 22
frames. If the game's frame gets shorter by a good part of what making them took, they stay off, and are tried again
(first 2x, then all) after 2 s, a wait that doubles to 64 s while the tries fail. If it does not, something else is slow
and they come back. When the game asks for a longer interval while they make it late (`game-speed` `realtime`), they
stop for 8 s to see whether it comes down. A single slow frame changes nothing, and neither do
slow frames when making the pictures took under 5 % of them (a load on a fast GPU). Each change is a line in the log.

### When each picture is shown

`vk_fg_first`: the first picture comes one step (the game's interval over the factor) after the last one of the frame
before, the others one step apart, and the game's own is the last. A frame that is late is shown when ready, and the
clock then comes back by at most a sixteenth of a step a frame until 1 ms is left between readiness and showing. The
game's own picture is therefore shown `(n - 1) / n` of its interval later than without frame generation: 8.3 ms at 60
with 2x.

The game's own waits (`vk-present.md#frame-pacing`, `latency.md#which-wait-paces-a-frame`) come first and are
unchanged. The provider's slot counts as issued at the first picture; only the game's own picture carries the latency
markers.

### Cuts and split screen

At full size the search counts the blocks whose best match still differs by more than 6 % of white. When they are more
than half, the two pictures are not one motion: the camera cut (each point has several: serve, replay, celebration). The
made pictures are dropped and the game's is shown alone, at once. The pair also starts over after a gap of more than
100 ms (loading, pause), when the factor falls to 1 and when the picture's size changes.

Split screen needs nothing of its own: each block finds its motion in the picture, so the two views move separately, and
the pixels along the border choose between both sides' vectors.

### Memory

The images for a picture size are made when it is first shown. Where the GPU has no room for them the game's own frames
are shown, and they are asked for again every ten seconds (`vk_fg_retry`): a card that was full while a court loaded is
not always full. The idea is mkw-recomp's (MIT, 4a874bac). Not seen on a full card.

## What the console does

It shows each picture of the game for one or two refreshes of a 60 Hz display.

## What we do the same and where we differ

Off is the console's way and costs nothing: no image, no program, the swapchain's usual size. On, the pictures the game
draws and its steps are the same; only more are shown.

## The options

| Option | What it does |
|---|---|
| `--framegen off\|auto\|2\|3\|4` | the most pictures shown per game frame (default `off`), live from the menu (Display > Sync). Between off and on the swapchain is made again, with images for them |

The performance monitor shows the pictures on screen and, under them, the game's own rate and the factor. `--shots` also saves the made
pictures (`<run>-f<frame>-g<k>.png`). The frame table has `fg_factor`, `fg_ms` (making them, submission to completion) and
`fg_late_ms` (the most any picture was handed over after its time). The end of the run logs the pictures made, the cuts
and how even the times were.

## How to test it

`--selftest=framegen-rate` (words, interval, factor on made-up displays, no switching near the limit),
`--selftest=framegen-fit` (when `auto` gives way, on a made-up PC),
`--selftest=framegen-pace` (even times under jitter, a late frame, no lasting backlog) and
`--selftest=gfx-vk-framegen --vk-validation 1` (on the GPU: a square that moved 40 pixels is halfway in the picture
between, a still plate is untouched, another scene is a cut).

Measured in the game's window (2026-12-22, 45822aa and the working tree, i9-11900K, RTX 5080, driver 621.47, the tutorial
court, picture 2560x1440, window 2405x1353, V-Sync on a 164.55 Hz display, `--framegen auto`):

| Cap | Factor | Shown a second | From even, mean | Pictures more than 1 ms off |
|---|---|---|---|---|
| 60 | 2 | 117.8 | 0.41 ms | 620 of 6,041 |
| 30 | 4 | 116.1 | 0.80 ms | 1,037 of 4,675 |

Giving way, same PC and day, the tournament match on grass at a cap of 60 (one run each, 88 to 108 s): with GPU time to
spare `auto` stayed at 2x for the whole run; at 4320 lines, where a frame takes the GPU 22 ms, `auto` made none but for a
quarter-second try now and then and the match ran at 40 to 43 fps, against 15 to 17 with `--framegen 2`.

At 60 making a picture took 0.78 ms (median, 95 % within 1.10 ms). Not measured: full screen, split screen.

## Known problems

- Not tested on AMD, Intel or Linux: the programs use the features the camera pass already needs
  (`shaderStorageImageExtendedFormats`) and make no assumption about subgroups.
- Text and thin outlines that slide over the court (a message box coming in) get ragged edges in the made pictures.
- A small fast object (the ball at the net) that moves further than its own size over a detailed background can blur or
  flicker in the made pictures: the search has one vector per 16x16 pixels.
- With it on, the match takes half the display's steps a second or fewer: the controls answer later than at the full rate.

## Code files

| File | Contents |
|---|---|
| `runtime/gfx/vk/vk_framegen.c/.h` | the generator: programs, images, search, synthesis, the cut |
| `runtime/gfx/vk/vk_fg_pace.c/.h` | how many pictures, and when |
| `runtime/gfx/vk/framegen/` | the compute programs |
| `runtime/gfx/vk/vk_present.c` | `generate`, `acquire_rest`, `compose`, `flip_group` |
| `runtime/tests/test_framegen.c` | the self-tests |
