# The player's settings: how each one's effect was proven

One row per setting of the menu (`../dev/reference/settings.md`): whether it applies at once or after a restart, where
its module reads it, and what was run to prove it. Literal: a test or run named here ran on the date and tree given,
with the result given; anything else says "not proven". Runs before 2026-12-11 that name "both CPU variants" ran the
`avx2` and the `noavx2` build the project had then (decision 0016 left one, x86-64-v3). Two kinds of proof:

- **Through the menu, in the game** (plano-7 M3, `#through-the-menu-in-the-game`): the game run with a pad script
  that opens the settings menu, changes the row like a player and closes it; the log's lines with their times, the
  module's own counters (logged at the change, "so far ...", and at the end of the run) and pictures of the window.
- **Self-tests** (plano-7 M1, `#self-tests`): `settings-next-start` (the value saved through the menu's interface and
  read at the next start), `settings-live-rows` and `ui-appliers` (a live row's change reaches its module's copy at
  once), and each module's own self-tests.

## Through the menu, in the game

Ran 2026-12-08 on branch `menu-ui` (the code of its commits; only the restart question's wording changed after the
runs), `avx2`, Mario Tennis Fever 1.1.1 with a copy of a save past the tutorial, `--gpu vulkan --audio null
--gamepads 0`, windowed (2405 x 1353 on a 2560 x 1440 monitor), each run with an empty settings folder
(`--config-dir`), on the Windows PC of this folder's `README.md` (i9-11900K, RTX 5080, NVIDIA 621.47). The routes are
`docs/dev/game/routes/menu-*-vk.txt`; the menu's pictures were taken of the window (`PrintWindow`), the game's own
frames with `--shots`; both stay under `build/` (they show the game).

| Run | Route | Menu |
|---|---|---|
| R1 | an earlier `menu-match-vk.txt` (the menu once; with a DualSense connected) | over the match's start, 103.2 to 111.2 s: V-Sync off; F11 at 116 and 121 s |
| R2 | `menu-advanced-vk.txt`, `--vk-viewport-max 16384`, a shader folder without 10 shaders the match asks for | on the title screen, 22.3 to 36.5 s: the Advanced tab's live rows, Vibration |
| R3 | `menu-restore-vk.txt`, `--vk-viewport-max 16384`, the same shader folder | over the match's introduction, 103.2 to 112.7 s: V-Sync off, Missing shaders 2; F1 at 120 s, Restore tab on Advanced and on Graphics |
| R4 | `menu-restart-vk.txt` | on the title screen: Language, Restart now at 27.2 s; the new run |
| R7 | `menu-match-vk.txt`, `--shots 5600-6900/40` | over the players' introduction, 103.2 to 111.2 s: V-Sync off; over a rally, 115.4 to 119.2 s; F11 at 121 and 124 s; F1 at 126.2 s: Menu language and Menu size |

| Setting | Applies | Proof (run: what was measured) |
|---|---|---|
| `present-mode` (named `vsync` in these runs; `vsync = 0` is now `mailbox`) | at once | R1: `cfg: vsync = 0 (menu)` at 108.22 s, then `vk present: swapchain 2405x1353, 3 images, MAILBOX` at 108.24 (FIFO before). The present thread's wait for the display slot, mean per frame: 7.1 ms (95-103 s), 14.9 ms (103-108 s, menu open), 0.16 to 0.23 ms from 111 s on. Frames shown: 57.5 to 60 a second before and 60.0 after: the game paces itself at 60 Hz, V-Sync off shows each frame sooner, not more often. R3: MAILBOX at 108.23 s, FIFO again at 124.45 s after Restore tab. R7: MAILBOX at 108.22 s. |
| `game-speed` | live row | Through the menu with a pad script: not proven. Through the menu's own path (`cfg_menu_set`, saved and applied live) in the game, 19/12 (the owner's PC while busy: RTX 5080, driver 621.47, Windows 11; commit 05e3664 plus the uncommitted tree), qGrass with a recorded pad and 14 ms more per picture (`MTF_DIAG_SPEED_FLIP`, `MTF_DIAG_CAP_FLIP`, run `g-flip` of packet E), each switch logged with its step: `realtime` 59.7 to 60.0 steps a second at either cap, `per-frame` 52.9 to 53.6 (slow motion, as before), back and forth four times. Pictures of the match with steps without a picture, 19/12 after the fix of the frame's end (`../dev/reference/frame-pipeline.md#the-end-of-a-frame`), same PC and tree: `realtime` with a made-up cost on grass, clay, the night court and the Tournament (14 ms) and Waluigi Pinball (18 ms), 59.99 to 60.01 steps and 30.0 pictures a second from step 1500, the HUD's score digits whole in every shot (zoomed crops; before the fix 31 to 41 crops flagged by the detector on Waluigi Pinball and the Tournament, 3 to 4 after, none of them a flat digit). Above 60, 19/12 (same PC and tree): the launcher `MTF Recomp.exe` from a full build, full screen 2560 × 1440 at 164.55 Hz (FIFO, VRR not confirmed), the owner's settings, no controllers (`--gamepads 0`), the input from a pad script, `menu-match-vk.txt` to the Tournament's match, then the menu opened with F1 five times; run `vf3-ptbr` in Brazilian Portuguese and `vf3-en` in English (the final tree's build). Each change logged (`cfg: game-speed = per-frame (menu)`), the match's rate switched as the menu closed. Over the match between the menus (`ptbr` / `en`, steps a second): cap 120 `realtime` 100.5 / 102.3 (the match's rate between 96 and 120), `per-frame` 117.3 / 108.9 (120 throughout); cap 96 `realtime` 96.1 / 96.1, `per-frame` 95.6 / 96.0; cap 60 `realtime` 60.0 / 60.0. Behind the menu 60 (`appletOE: focus 3`, then `step-rate: 60`). |
| `frame-rate-cap` | live row | Through the menu with a pad script: not proven. Self-test `light-scope` (`runtime/tests/test_light.c`): 30 set through `cfg_menu_set` gives a picture every 2nd step, 60 every step. In the game, run `g-flip` (see `game-speed`): `realtime` at 30 59.9 steps and 30.0 pictures a second, `per-frame` at 30 53.3 and 26.7 with the made-up cost (59.1 and 29.6 once it settled), `per-frame` at 60 one picture every step. With a picture every 2nd step forced (`MTF_DIAG_DRAW_SKIP=2`, what the cap at 30 gives) after the fix of the frame's end, 19/12: the score digits whole on the five courts tried (see `game-speed`). Above 60, runs `vf3-ptbr` and `vf3-en` (see `game-speed`): RIGHT cycled 60, 80, 90, 96, 120 and wrapped to 30, X gave 60 again, each logged (`cfg: frame-rate-cap = 80 (menu)`); the window's pictures show the row's label, its help and each value's own help in both languages (they stay under `build/`); after the menu closed the match ran at the chosen rate (see `game-speed`). One harness run a rate (qGrass, `per-frame`, 98 s of match, `--window 0`): 80, 90, 96 and 120 gave 79.93, 89.96, 95.92 and 117.75 steps and 58.9 to 60.0 game steps a second; 144 to 240 held only 115 to 132 steps a second on this busy PC and were omitted from that build. On 21/12 the menu and launcher added 72, 100, 144, 160, 165, 180, 192 and 240. See [delivery at 30 and above 60](../dev/reference/frame-pipeline.md#frame-delivery-at-30-and-above-60) for the live test at 240. The `step-high-caps` self-test checks all rates against the actual table. |
| `fullscreen` | at once | R1, F11 (which sets this row through the menu, `cfg: fullscreen = 1 (menu)`): `the window is full screen (borderless, on its monitor)` at 116.23 s and `swapchain 2560x1440` at 116.26 (the monitor's size; 2405x1353 before); the window's client area 2560 x 1440 at 0,0 at 118 s; F11 again: `a window again` at 121.23 s, `swapchain 2405x1353` at 121.24. R7: full screen at 121.21 s (2560x1440 at 121.24), a window at 124.22 s (2405x1353 at 124.23). |
| `vk-indirect-draws` | at once | R3 (on): `1830 indirect draws ..., 0 not drawn`. R2 (off at 23.27 s, before the first indirect draw): `0 indirect draws ..., 1576 not drawn`, `indirect draws not drawn: --vk-indirect-draws 0` at 92.6 s. (R1 had none: their shaders were still being translated.) |
| `vk-viewport-fix` | at once | R3 (on, `--vk-viewport-max 16384`): 3,886 draws past the limit corrected by the program, 59,398 kept inside. R2 (off at 24.48 s, "so far 0 ... fixed, 0 kept"): 0 corrected, 97,650 kept. |
| `vk-mem-trim` | at once | R2: off at 25.68 s, "so far 4 upload arena chunks and 0 blocks given back"; at the end 4 chunks (`--vk-mem-trim 0`). With it on: 84 chunks (R3), 30 (R1). |
| `vk-translate` (no row since plano-23 stage 1: the command line only) | at once | R3 (1): at 78.7 to 78.9 s eleven `is not translated: translating it now; its draws are skipped until then`, translated on the worker. R2 (2 from 26.47 s): the same shaders translated on the replay thread one after another (85.8 to 92.1 s, 0.47 to 0.60 s each) with no "skipped until then" line: their draws waited. The value 0 was not run. |
| `vk-serial` | at once | R2: on at 27.27 s ("so far 0 jobs waited for"), off at 28.87 s ("380"); at the end `380 jobs waited for at once`. R3 (off): 0. |
| `mutex-spin` | restart | Windows, 2026-12-11, runtime `3012086`. Both CPU variants passed the full self-test suite at 0 µs. At 200 µs, `mutex-spin` and `mutex-spin-cores` each passed 200/200 runs per variant. With affinity restricted to one logical CPU before startup, each variant completed the convoy once with all three spin counters at zero. In the game, 2026-12-12, branch `sched-convoy`, court route, three quiet runs at 50 µs alternated with four at 0: the entrance's seven long frames 106.9 to 113.7 ms on average (worst 117.7 to 123.3) against 120.7 to 125.9 (worst 130.2 to 136.1), mutex sleeps per long frame 8,987 to 9,122 against 14,393 to 14,898, the match the same; still seven frames over 100 ms in every run, so the default stays 0 (`../dev/reference/threads.md#mutex-spin`). |
| `mutex-spin-handoff` | restart | `kern_init` reads the switch at startup. Windows 2026-12-17, `05e3664` with local changes, i9-11900K, RTX 5080 driver 621.47. In Academy clay Free Play at 1440p the command-line switch with a 50 µs budget recorded 36,834 polls during owner resumption and 21,016 grants without sleeping. [Results](../dev/reference/threads.md#mutex-spin). |
| `ipc-yield` | at once | R2: off at 30.47 s ("10404 of 10404 requests" gave their core up), on at 32.48 s ("10404 of 11205"): 801 requests in those 2 s without; at the end 42,441 requests, 41,640 with the core given up (all but those 801). |
| `vibration` | at once | R2: off at 35.87 s ("so far 0 vibration values held back"); at the end `41388 vibration values held back by the vibration setting`, none played to any device. R3 (on): 0 held back. No real controller in these runs: the values stop at npad, before any device. |
| `language` | restart | R4: `cfg: language = ja (menu), after a restart` at 25.79 s; closing asked Restart now / Later; Restart now: `a new run started with the same arguments; this one ends` at 27.19 s. The new run (the same command line): `cfg: language = ja (settings.toml:4)`, `settings: system language ja (option ja, ...)`, the game asks `GetDesiredLanguage`. |
| `menu-language` | at once | R4's new run: `ui: menu language en (menu-language=auto)` (automatic follows the console's language; the menu has no Japanese strings). R7: `cfg: menu-language = en (menu)` and `ui: menu language en (menu-language=en)` at 128.00 s; the window's picture at 129.6 s has the menu in English (Portuguese at 116.5 s: automatic follows these runs' system language, pt-BR). |
| `menu-size` | at once | R7: `cfg: menu-size = large (menu)` at 128.91 s; in the window's pictures the tabs' L key cap is 33 x 31 pixels at 116.5 s (Medium) and 41 x 39 at 129.6 s (Large): 1.25 times, Large's 125%. |
| `perf-monitor` | at once | A1 (`#the-performance-monitor`): F10 at 24.20, 27.20, 30.20, 33.20 and 36.20 s (`cfg: perf-monitor = fps (menu)` ... `dev`), each followed by the monitor's line (`ui: performance monitor fps at top-right: 60 FPS ...`); the row moved from Dev to Breakdown at 46.01 s; F10 at 51.20 (dev) and 55.20 (off). The pictures at 26.5 to 38.5 s show each level, at 22, 56.5 and 60 s nothing of it. |
| `perf-position` | at once | A1: `cfg: perf-position = top-left (menu)` at 43.61 s, `bottom-right` at 44.02; over the open menu the head stays at the top right (pictures at 41.5 and 44.5 s), after it closes the monitor is at the bottom right (49.5, 53.5 s). |
| Restore tab | (both) | R3: Restore on Advanced (`cfg: vk-translate = 1 (menu)` at 122.31 s) and on Graphics (`cfg: vsync = 1 (menu)` at 124.42, FIFO at 124.45): `settings.toml` left with its three comment lines and no setting. |
| Restart now | | R4 (above). In a first R4 attempt the new run died 0.5 s into its start in the known early crash (`sdk+0x149c70`, `../dev/reference/input.md#known-problems`); the second attempt's new run started and ran its 45 s. |

The pause: [The game's pause](#the-games-pause).

Not proven through the menu in a game run (only by the self-tests below): `vk-device` (one GPU in this PC),
`audio-output` (every run had `--audio null`), `keyboard`, `keyboard-map` (the keys page), `face-buttons`,
`button-glyphs`, `hd-rumble`, `player1`..`player4` (no real controller was used: `--gamepads 0`), `vk-unwritten-inputs`,
`vk-pools-lazy`, `hid-batch` (restart rows not changed in these runs), the amiibo page, `window-size` (plano-23 stage
2, 2026-12-11: no game run since it was added).

### The game's pause

The menu tells the game it lost the focus (AppletOE message 15, `GetCurrentFocusState` 3), as the system tells an
application that HOME's menu covers it (`../dev/reference/ui.md#pause`). Measured:

- The game takes the message (`ReceiveMessage` then `GetCurrentFocusState`, R1) and, while it is out of focus,
  presents black pictures, identical frame to frame (R3: frames 5640 to 5880, and 6360 to 6440 at the second
  opening, mean difference 0.00), at 59 to 60 a second. The menu is therefore drawn over black, not over the game.
- The match stands still and goes on from where it was. R7, the menu over a rally (open 115.40 s, closed 119.21 s):
  the game's last picture before the black (frame 6200, about 115.7 s) has Mario's serve reaching Toad; its first
  picture after it (frame 6440, about 119.7 s) has Toad's return just past Mario; the point (0-15) is shown at
  120.4 s. About 1 s of play in the 3.8 s the menu was open: the game draws a few more frames after the message
  before it stops, and starts again at once after the second one. Had it kept playing, the point would have ended
  about 3 s before the menu closed. R3, the menu over the introduction: Daisy's introduction at 102.5 s, the menu
  open from 103.2 to 112.7 s, Mario's introduction after it (114 and 116 s), as without the menu.
- What the console does for this game is not this: it asks `SetFocusHandlingMode(0, 0, 1)` with out-of-focus
  suspending off, which in libnx's reading is "suspended by the system while HOME's menu or sleep has it", not told
  by a message. The run shows the game handles the message anyway; nothing of ours stops the game's threads.

### Scene effects and session order

2026-12-17. Windows 11, Core i9-11900K, RTX 5080 driver 621.47, tree based on `05e3664`,
Mario Tennis Fever 1.1.1, 2560 x 1440 with the Portuguese menu in a 960 x 540 window and validation on.
Each run used separate test folders. For the [practice route](../dev/game/routes/menu-quality-vk.txt)
start with SMAA High, FXAA off and the four optional switches at their defaults. These times are
from the first run. At 56.26 s the menu closed with four changes and the restart deferred.

| Setting | Changed in the menu | Observed |
|---|---|---|
| `texture-af` | 49.05 s | First eligible sampler at 56.28 s, 4x on a device with a 16x limit. |
| `shadow-hd` | 50.26 s | A four-layer 1024 x 1024 depth clear stayed at the original size. The next start with the saved file produced 2048 x 2048. |
| `gtao` | 51.45 s | Missing depth at 56.30 s bypassed the effect. The first matched 2560 x 1440 scene ran it at 56.78 s. |
| `smaa-scene` | 55.06 s | The scene pass ran at 56.30 s, before UI. The preset stayed High. |

The first attempt to reload shadows exposed a launch-order bug. After the fix, the second start
read all four saved choices. Running the route again turned them all off. The depth clear remained
2048 x 2048 after closing the menu at frame 3400, then returned to 1024 x 1024 on the third start
with [practice-vk.txt](../dev/game/routes/practice-vk.txt), frames 2130 and 2250. The resulting file
preserved the original AA settings. No draw or dispatch was skipped and validation logged no messages.
See [the same-frame comparison](../research/runtime-review.md#optional-scene-effects-across-modes).

Four scripted controllers opened Controls > Players once at the title. The first and fourth changed
places at 19.25 s. Plus and Minus held on different devices at 21 s left the menu open. Disconnecting
device four at 22 s vacated player one. It returned there at 23 s. The menu closed at 25.25 s with
zero settings changes and 16,058 samples held back from the game. The run logged zero validation
messages. `input-session-order` checks the sampled buttons, vibration stop, player numbers, stale
selection, empty places and reconnection. Four physical controllers were not tested together.

### Returning from F1 at full scene resolution

On 2026-12-17, 1.1.1, RTX 5080, DLAA at 2560 × 1440, the same scripted court entrance and
two focus changes with no setting changed gave 1024 × 576 for 403 and 351 ms after closing F1 at game
scale. At 100% every reported input stayed at 2560 × 1440. Five more open/close cycles in an ordinary
launcher session on this build also kept 2560 × 1440. The [trace and guard](../dev/reference/vi.md#native-render-resolution)
describe this separately from the reconstruction presets.

### Temporal methods and turning AA off

2026-12-17, working tree over `05e3664`. Windows 11, i9-11900K, RTX 5080, NVIDIA 621.47.
The runtime, installer and native launcher use NVIDIA DLSS, AMD FSR and Intel XeSS-SR as optional downloads.
The approved local installation verified SHA-256 for all seven files. All four DLLs had valid Windows signatures.
No frame generation package was installed. The in-game menu presented NVIDIA and compatible FSR on this card.
The XeSS run below uses the replay path. No AMD or Intel hardware was available.

- Start practice with a scratch save, controller script and Portuguese menu. Open with Plus and Minus, press R,
  select Method and cycle. The previously selected row retained focus through the change in scene-scale visibility.
  DLAA evaluated 569 of 569 views. FSR Native AA evaluated 532 of 536. FSR Quality evaluated 653 of 656,
  including 650 reduced scenes at 1706 × 960 for 2560 × 1440 output. Pending contexts left the original picture.
- Start with DLSS Quality and high scene-only SMAA stored. Select Automatic then Off. The running session
  still used DLSS (622 of 622). On the next boot the method was Off and GTAO ran without SMAA. Return to
  Game original. The following boot restored high SMAA before UI. The [menu route](../dev/game/routes/menu-quality-vk.txt)
  toggled all four scene effects in their revised order, first off then on. All four runs skipped zero graphics
  draws and compute dispatches, with zero Vulkan validation messages.
- A separate normal-speed doubles run evaluated 6,793 DLSS views, 6,531 at reduced resolution. The 2,087
  object and 1,178,576 byte peaks fit both generations. All 1,465,271 moving solids queued in this run were
  drawn. This run had validation disabled. The earlier validation run reached the serve with four players.
  Portrait and unsupported views stay on the original path.
- `ui-appliers` exercises five starts with no vendor capabilities. `ui-upscale` checks NVIDIA, AMD and Intel
  capability combinations and hidden names in help. `ui-menu-fit` covers the 14 menu languages. These and
  the scene, object and provider doubles passed on Windows and on Ubuntu 24.04 under WSL. The Linux replay
  check used software Vulkan. Physical Linux and Steam Deck performance remain untested.
- 2026-12-19, the tree of the review of 2026-12-20 over `329e9b9` (same PC and driver): with the menu's
  vendor gate gone (XeSS offered on any GPU whose own probe succeeds), the XeSS 2.0.2 runtime's probe on the RTX 5080
  said `ready`; a qGrass match started with XeSS at native quality evaluated 2,882 of 2,882 views (1,473,771
  jittered draws) at 2560 × 1440 with zero Vulkan validation messages, and the pictures were right. XeSS on AMD and
  Intel GPUs: not tested. Changing Method or Mode in a running match is stored for the next start, as the row says
  (`../dev/reference/vk-backend.md#the-upscaler-row`); the live rows changed in a match with each upscaler on are in
  [frame-pipeline.md](../dev/reference/frame-pipeline.md#measured-after-the-review-of-2026-12-20).

### Split screen with an upscaler

2026-12-30, Windows 11, i9-11900K, RTX 5080, 2560 x 1440, two players side by side, routes `split-screen-player-*-vk.txt`, the
uncommitted tree of that day over the last commit. Both halves were looked at in the pictures.

| Setting | Views evaluated | Validation messages |
|---|---|---|
| DLSS native (DLAA) | 685 of 685, two a frame (before the change one a frame, the second half without anti-aliasing) | 0 |
| FSR 3.1.6 Performance, 638 x 720 to 1276 x 1440 a view | 1,642 of 1,645 (3 while its context was being made) | 0, layer off |
| DLSS Performance with DLSS 5, a model for each view | 498 of 498 | 0 |

Not tested: three and four players, XeSS, AMD and Intel GPUs, Linux.

### A picture wider than 16:9

2026-12-22, Windows 11, i9-11900K, RTX 5080 (driver 621.47), one 2560 x 1440 monitor, so the wide pictures were shown in
a window; commit 329e9b9 plus the uncommitted tree; 1440 lines, frame-rate cap 60, routes `tournament-vk.txt` and
`split-screen-player-*-vk.txt`. Pictures of the same frames were compared by eye with 16:9.

| `aspect-ratio` | Seen right |
|---|---|
| `21x9` | opening film, title, menus, the racket preview's film, the racket's banner, the introduction, scores, prompts over the player, a rally; split screen: menus, scores, prompts, the talking flower, the pause |
| `32x9` | opening film, the racket preview, the banner, the serve; split screen: scores, prompts, the pause |
| `game` | the same picture as before the option (film, title, split screen) |

At 32:9 split screen the prompt "Lançar" touches the left player's score.

| With `21x9` | Views evaluated |
|---|---|
| DLSS native | 1,376 of 1,376 (split screen) |
| DLSS Quality, 2293 x 960 to 3440 x 1440 | 1,141 of 1,141 |
| FSR 3.1 Performance, 1720 x 720 to 3440 x 1440 | 1,162 |
| DLSS Quality with frame generation 2x | 1,142 of 1,142; 119.6 pictures a second, 0.127 ms from even |

Not tested: a real ultrawide monitor, so `auto` there too (its rule: self-test `wide-picture`); Adventure's films; three
and four players; the console's applets; the settings menu over a wide picture; XeSS; Linux, AMD, Intel.

## The window on the desktop

The options of `../dev/reference/window.md`. Ran 2026-12-08 on branch `pc-window` (the code of its first commit),
`avx2`, Mario Tennis Fever 1.1.1 with a copy of a save past the tutorial, `--gpu vulkan --audio null`, windowed (2405
x 1353 on a 2560 x 1440 monitor), an empty settings folder, on the same Windows PC. Beside each run a probe (a script
under `build/`, not versioned) read every 50 ms the window in front (`GetForegroundWindow`), the pointer
(`GetCursorInfo`) and the system's execution state (`CallNtPowerInformation(SystemExecutionState)`: bit 0x2 is a
request that keeps the display on), and could move the pointer (`SetCursorPos`).

| Run | What | Probe |
|---|---|---|
| W1 | `--pad-script` pressing ZL at 14 s, `--seconds 22`; the defaults (`window-focus 1`) | the pointer onto the window at 8 s, moved 8 pixels at 13 s, back where it was at 19 s; before the run the terminal was in front |
| W2 | `--window-focus 0`, ZL at 6 s, `--seconds 12` | nothing moved |
| H1 | the watchdog's run (`#the-watchdog`), `--window-focus 0`; by then a mouse was connected and someone at the PC clicked the window twice (the pointer came over it just before the window took the focus, at 19.9 and 37.3 s) | the window minimized from 11.7 to 19.7 s |

| Option | Applies | Proof (run: what was measured) |
|---|---|---|
| `window-focus` | when the window opens | W1 (1): the window in front from its first sighting (1.90 s) to the end; the log's `desktop: the window is open, in front with the keyboard focus (window-focus 1)` at 2.02 s. Windows' foreground lock did not refuse it there (`window.md#the-focus` says when it can). W2 (0): another window in front all along; `without the keyboard focus (window-focus 0)` at 1.69 s. |
| `cursor-hide` | at once | W1: `pointer hidden (the mouse rested 2.5 s)` at 4.78 s (the window opened at 2.02 s), `shown (the mouse moved)` at 8.03 (the probe moved it at 8.01), hidden at 10.54, shown at 13.04 (moved at 13.00), `hidden (a controller was used)` at 14.29 (ZL at 14 s), shown at 19.05, hidden at 21.55; the end report: 1 by a controller, 3 by the mouse resting, 3 shown by a movement. W2: ZL with the window behind hid nothing. During W1 and W2 the PC had no mouse (`GetSystemMetrics(SM_MOUSEPRESENT)` 0) and Windows drew no pointer at all; in H1 one was connected: with the window in front, `pointer hidden (the mouse rested 2.5 s)` at 22.23 s and the probe's `GetCursorInfo` saw the pointer gone at 22.33 s; `shown (the mouse moved)` at 25.23 s, the pointer back at 25.31 s. Not seen on screen: the hide by a controller (W1's had no pointer to hide). |
| `keep-awake` | at once | W1: the execution state 0x1 before, 0x3 (the display request) at 2.11 s, 0x1 at the exit (22.61 s); the log's `display kept awake (the window is in front)` at 2.02 s and `display kept awake 20.3 s` at the end. W2 (window behind): never 0x2, `kept awake 0.0 s`. H1, the focus taken and lost twice in the middle of the run: 0x3 at 20.06 s and 37.36 s, 0x1 at 26.57 s and 39.33 s, each within 0.1 s of the log's `display kept awake` / `display left to the system's idle timers again (the window lost the focus)`. The value 0 was not run in the game (the self-tests below). |
| the manifest (no option) | at the start | W1 and W2: `host: the manifest made the process per-monitor DPI aware (v2), its code page UTF-8`. Not run on a display scaled above 100 % (this monitor is at 100 %), nor with a path outside ASCII. |

The menu's rows `cursor-hide` and `keep-awake` were not changed through the menu in a game run; their appliers are
the self-tests' (below).

## The watchdog

Not menu rows: the options of `../dev/reference/build.md#the-watchdog`. Run H1 (above, branch `pc-window`, the
code of its second commit): no `--timeout`, `--hang 5`; the probe minimized the window from 11.7 to 19.7 s and, at
35.6 s, suspended the game's main thread (the host thread `guest-51`, the guest's `MainThread`, which presents the
frames) with `SuspendThread`.

| Option | Proof (run: what was measured) |
|---|---|
| `timeout` | H1: `cfg: timeout = 0 (default)`, the start line `watchdog: no limit on the run's length (--timeout)`, and the run went on to 41 s (it would have ended at 30 s before). The gate's self-tests still end within their `--timeout 60`. |
| `hang` | H1: 8 s minimized with `--hang 5` and no hang: the frames went on at 60 a second (frame 571 at 11.0 s, 1110 at 20.0 s). Main thread suspended at 35.6 s: `watchdog: no frame presented for 5 s after frame 2035 (--hang; ...): the game is stuck; the threads:` at 41.01 s, the threads' states (thread 0x51 among them), `kernel: process exit 3: watchdog: hang` at 41.02 s. The settings menu's time and a sleep gap: self-test `watchdog-hang-rule` only. The path where the threads' states cannot be written (the kernel's lock held) was not reached in a run. |

## Closing the window

No option: the behaviour of `../dev/reference/window.md#closing`. Ran 2026-12-08 on branch `pc-window` (the code of
its third commit), as the runs above, `--window-focus 0`; the probe posted `WM_CLOSE` to the window (what its close
button sends).

| Run | What | Log |
|---|---|---|
| C1 | `WM_CLOSE` 25 s after the window appeared | `vk present: the window was closed` at 26.542 s; `appletOE: exit requested (message 4 queued)` 26.544; `appletOE: message 4 delivered` 26.544 on the game's message thread; `ISelfController cmd 2 UnlockExit` and `exit unlocked (the answer to message 4)` 26.544; `close: the game answered the close request (UnlockExit) after 2 ms`, `close: no save commit under way`, `kernel: process exit 0: the window was closed` 26.546. The process was gone 0.4 s after the close (the end-of-run report). |
| C2 | every guest thread suspended at 20 s (the probe, 32 threads: a game that cannot answer), `WM_CLOSE` 1 s later; `--hang 30` | `the window was closed` at 22.596 s, `exit requested (message 4 queued)` 22.598, nothing from the game, `close: the game did not answer the close request within 3 s: the run ends anyway` 25.599, `no save commit under way`, `process exit 0` 25.599. The thread that answers message 4 is the game's thread 0x74 (prio 33), not its `MainThread`: `message 1 delivered` came on it at the boot. |

The first try of C2 died at 0.98 s with the known start-up fault (`sdk+0x149c70`, exit 78) before any window; the
second is the one above. A save commit under way at the close was not met in a run (a commit lasts milliseconds and
the game commits rarely): self-test `saves-commit-wait` only. The close before the game locked its exit (the first
1.4 s of the boot, before the window appears) cannot happen from the window: self-test `services-application`.
### The performance monitor

Ran 2026-12-09 on branch `perf-overlay` (the code of the commit that adds this section, built at 07:48; nothing of
the runtime changed after it), `avx2`, the same PC (i9-11900K with 16 logical processors and 63.8 GiB, RTX 5080,
NVIDIA 621.47, one 2560 x 1440 display at 165 Hz), windowed (2405 x 1353), `--gpu vulkan --audio null --gamepads 0`,
a copy of a save past the tutorial, an empty settings folder each run. The display was on and unlocked: every run
presented about 60 frames a second (a locked display gives about 258 ms a frame). The window's pictures
(`PrintWindow`) stay under `build/` (they show the game); each was looked at cut to its corner at full size.

| Run | Route | What |
|---|---|---|
| A1 | `../dev/game/routes/perf-monitor-vk.txt`, 66 s, the default corner | each level at the top right, the head over the open menu, the bottom right, off |
| T1 | the title movie skipped (A at 20 s), the main menu (A at 30 s); `MTF_PERF_MONITOR=dev`, 62 s | pictures at 25, 35, 45 and 55 s, each followed at once by Task Manager's figures |
| D1-D3 | as T1, 60 s, with the monitor off and at `dev` (the most it does), alternating | the cost |

**A1** (25-39 s: 60.00 presents a second, gap mean 16.67 ms): at 26.5 s FPS, 29.5 Frame time, 32.5 Graph, 35.5
Breakdown and 38.5 Dev, each at the top right, its margin 34 px (2.5 % of 1353 lines); at 26.5 s the ink of "FPS"
ends 35 px from the right edge and the number's starts 40 px from the top (a glyph's top is under its em box's); at 41.5 and 44.5 s (the menu open, the second after the position went to Bottom
right) the head alone at the top right under the menu's "game paused · tab" line; at 49.5 s Breakdown and 53.5 s Dev at
the bottom right; at 22, 56.5 and 60 s (off) nothing of the monitor. The end of the run: 522 pictures of it alone,
0.155 ms of the menu thread's work each, 412 heads over the open menu; 2,039 presents while hidden, each one flag read.

**T1**, the monitor's figures (read off the picture) beside Task Manager's, read 0.15 to 0.25 s after it from the
counters Task Manager shows (`Working Set - Private`, `% Processor Time` over the last second, `GPU Process Memory`
and `GPU Adapter Memory` Dedicated Usage, `Available Bytes`, `Modified Page List Bytes`; the names from the registry
and `Win32_VideoController`):

| Figure | Monitor at 25 / 35 / 45 / 55 s | Task Manager at the same moments |
|---|---|---|
| RAM, this process | 1.1 / 1.1 / 1.1 / 1.1 GB | private working set (the Details tab's Memory) 1.074 / 1.103 / 1.103 / 1.103 GiB |
| RAM, the PC | 14.0 / 14.1 / 14.0 / 14.0 of 63.8 GB | total less available 14.05 / 14.11 / 14.05 / 14.04 of 63.80 GiB; Task Manager's "In use" also leaves out the modified list (0.44 GiB): 13.61 / 13.67 / 13.61 / 13.59; its "64 GB" is the installed size |
| CPU, this process | 3 / 7 / 4 / 7 % of 16 logical CPUs | 3.23 / 8.03 / 5.41 / 5.36 % of all 16 (51.6 / 128.5 / 86.6 / 85.8 % of one). The monitor's is the last half second, the counter's the last second: single readings scatter; over 22-60 s the run's frame table gives 0.884 processors, 5.5 % |
| VRAM | 0.8 of 14.9 GB at all four | the process's dedicated GPU memory 0.696 / 0.704 / 0.704 / 0.704 GiB; all processes' 1.99 to 2.01; the card's 15.92 GiB (Task Manager's 16.0 GB). The monitor's is Vulkan's `heapUsage` (780 MiB at the end of the run), the driver's own count, about 60 MiB over the per-process counter; 14.9 is the budget the driver gives this process now, not the card's size |
| Processor | 11th Gen Intel Core i9-11900K | 11th Gen Intel(R) Core(TM) i9-11900K @ 3.50GHz, 16 logical processors (the monitor drops the marks and the clock, as Longshot does) |
| GPU, driver | NVIDIA GeForce RTX 5080, NVIDIA 621.47 | NVIDIA GeForce RTX 5080, driver 32.0.16.2147 (Windows' form of 621.47) |
| The display's refresh (the target's check) | 165 Hz (log); the target stays the game's 16.7 ms | 164 Hz (`Win32_VideoController`) |

**D1-D3**, the cost, 35-59 s of each run (the main menu); started at 08:24:56, each run about a minute after the one
before:

| Run | Presents a second | Gaps over 20 ms (game; shown) | p99 gap | The process's CPU | Present thread a frame | Pictures shown again | The menu thread a picture |
|---|---|---|---|---|---|---|---|
| D1 off | 59.17 | 313; 20 | 31.9 ms | 0.902 processors | 0.383 ms | 0 | - |
| D1 dev | 59.83 | 107; 5 | 28.0 ms | 1.004 | 0.455 ms | 112 | 0.276 ms, 1,424 pictures |
| D2 off | 59.67 | 144; 8 | 30.1 ms | 0.952 | 0.539 ms | 0 | - |
| D2 dev | 59.00 | 330; 24 | 31.3 ms | 1.005 | 0.369 ms | 251 | 0.284 ms, 1,341 |
| D3 off | 59.92 | 85; 3 | 26.4 ms | 1.018 | 0.208 ms | 0 | - |
| D3 dev | 59.25 | 287; 18 | 31.4 ms | 0.902 | 0.200 ms | 184 | 0.275 ms, 1,362 |

The process's CPU: off 0.902 to 1.018 processors (mean 0.957), at Dev 0.902 to 1.005 (mean 0.970): within the runs'
spread. The menu thread's own work is about 0.28 ms a picture at about 23 pictures a second (0.006 processors). The
frame pacing is within the spread too. "Pictures shown again" is the present thread's re-show while an overlay list is
up (`../dev/reference/perf-monitor.md#known-problems`). An earlier pair on the same build (07:54-08:01) gave 0.962 /
0.963 / 0.921 off and 1.077 / 0.987 / 1.019 at Dev.

Seen in every one of these runs, with the monitor off or on, and not looked into: in the main menu the game's presents
have 85 to 330 gaps over 20 ms in 24 s (p99 26 to 32 ms) while the display's shows have 3 to 24.

## Self-tests

Ran 2026-12-08 on branch `menu-ui`, `avx2` (108 self-tests, 0 failed; the gate's numbers for both variants are in
its output). `settings-next-start` sets the row through the menu's interface (`cfg_menu_set`), makes a second store as
a start makes it (the modules' part registered as `main.c` does, then the file read) and finds the value there, from
`settings.toml:N`: it proves the value reaches what the module reads, not what the module does with it. The rows
`cursor-hide` and `keep-awake` and the `window-*` tests ran later the same day on branch `pc-window`, in the gate of
its first commit (both variants).

| Setting | Read where | Saved, read at the next start | Its effect in the module (self-tests) |
|---|---|---|---|
| `upscaler` (old name `vk-view-provider`) | `vk_backend_make` reads it at start (Graphics → Upscaling, default `game`); the game's back end probes both engines at every start whatever it says | `settings-next-start`; `settings-values-a-pc-may-lack` (the old name in a file and on the command line) | 2026-12-11, branch `upscaler-menu`, Windows, RTX 5080, driver 621.47: `gfx-vk-view-replay` compares all seven presented pictures under `game` and `copy` and with DLSS and FSR refused (both looked for, as the game does) and checks colour and depth; `gfx-vk-view-history` counts resets and destruction; `settings-values-a-pc-may-lack` (`dlss` and `fsr` offered only with their capability, a saved engine kept and named); `ui-upscale` (each status line). No engine draws: not proven in the game. [The upscaler row](../dev/reference/vk-backend.md#the-upscaler-row) |
| `upscale-quality`, `upscale-sharpness` | read when the engine starts (`vk_dlss_start`, `vk_fsr_probe`); Graphics → Upscaling, Native, no sharpening | restart rows; `settings-values-a-pc-may-lack` (shown with their engine) | 2026-12-11, branch `upscaler-menu`: `gfx-vk-fsr` checks all five AMD size queries, 37% sharpening in the dispatch, and the menu's size asked once; `gfx-vk-dlss` the Quality callback (1903×1071 for 1920×1080) through the menu's table; `gfx-vk-dlss-real` with the pinned 310.9.16 DLL gave 1920×1080, 1280×720, 1114×626, 960×540 and 640×360 for Native to Ultra performance; `ui-upscale` the sizes shown. |
| `vk-fsr-path` | Explicit AMD runtime directory, otherwise automatic discovery. | Command line or environment | `gfx-vk-view-replay` checks the seven original frames with a refused explicit path. `gfx-vk-fsr-real` on RTX 5080, driver 621.47, reported the missing runtime pair. |
| `dlss-model`, `vk-dlss-path` | `dlss-model`: Graphics → Upscaling, read when DLSS starts, default `default`; `vk-dlss-path`: the feature's location, at startup | restart row; command line or environment | `gfx-vk-dlss`, `gfx-vk-dlss-real`. The fake checks model K at feature creation and in the menu's status. The real probe accepts an external feature path. |
| `dlss5` and `dlss5-*` | `vk_neural.c`: copies read once a scene, set by their appliers | live rows, shown only with NVIDIA's file | `gfx-vk-neural` (parameters over a fake driver), `ui-upscale` (hidden without the capability); the passes in a match with `--vk-neural-check` on an RTX 5080, 2026-12-23. NVIDIA's model in matches with DLAA the same day: no trails after the fix, 2.0 ms a frame |
| `present-mode` | `vk_present.c`: `g_o.present_mode`, set at the start and by its applier | `settings-next-start` | `ui-appliers` (the applier asks for the swapchain to be made again); `present-mode` (the mode picked from what a surface offers) |
| `slot-phase` | `nvn_pace.c`: its mode, set at the start and by its applier (`nvn_pace_settings`), read at each present of the window | `settings-next-start` | `ui-appliers` (the row's change reaches the window's next present); `present-slot-follow` (`follow`'s rule on a made-up clock; `fixed` the same slots as the rule before the row on 20,000 made-up presents) |
| `low-latency`, `low-latency-boost` (Display, Latency; plano-29 stage 4, 2026-12-12, branch `low-latency`) | `runtime/core/base/latency.c` (`latency_settings`, applier on both keys), `vk_present.c` (`on_low_latency`: the swapchain made again for Reflex), providers `vk_reflex.c`, `vk_anti_lag.c` | `settings-next-start` | `latency-off`, `latency-markers`, `latency-skipped-repeated`, `latency-swapchain-pause`, `latency-live-mode`, `latency-one-pacer`, `latency-capability` on a fake provider (`../dev/reference/latency.md#how-to-test-it`); `tests/test_settings.py` (rows, defaults, the Boost capability). NVIDIA (Reflex): to be measured by the coordinator on the RTX 5080. AMD (Anti-Lag 2): not tested. Intel (own pacing): not tested. Linux: not tested. No game run and no GPU in these tests |
| `precise-wait` | `platform` `plat_sleep_until`, at each frame-pacing wait (command line and environment only: no menu row) | not a menu row | `present-precise-wait` (never early; median lateness 0.001 ms against 0.321 ms) |
| `fullscreen` | `vk_present.c`: `g_fullscreen`, the window's mode changed on the present thread | (default) | `ui-appliers` |
| `window-size` (plano-23 stage 2) | `vk_present.c`: `g_wsize`, set by its applier, the window resized on the present thread before the next picture; a drag saved through `cfg_menu_set`; `vk_window_size.c` its check and list | `settings-next-start` | `ui-appliers` (the request, a bad size refused, a drag saved and listed, full screen); `present-window-size` (the area asked for); `window-appliers` (the capability, hidden in full screen). The window's real size on a desktop: not proven (no game run) |
| `cursor-hide` | `desktop.c`: its copy, set at the start and by its applier, read four times a second | `settings-next-start` (the desktop's copy at the next start) | `window-appliers` (the menu's change and Restore reach the copy); `window-cursor-rule` (2.5 s at rest, a controller, the menu, the focus) |
| `keep-awake` | `desktop.c`: the same; the row is shown only where the system can do it (capability `keep-awake`: Windows) | `settings-next-start` | `window-appliers`; `window-awake-rule` (in front, not minimized) |
| `scene-scale` (plano-23 stage 3a; was `game-scene-scale`) | `ov_resolution.c` `ov_resolution_layer`, once when the game makes its layer (`cfg_choice`) | `settings-next-start`; the old name in a file, on the command line and in the environment: `settings-scene-scale-old-name` | not proven by a self-test (the game's renderer); in games before stage 3a under its old name: `README.md#video-settings-and-skipped-work`. The new default (100) was not run in a game when this was written |
| `vk-device` | `main.c` (`VkConfig`), then `vk_ctx.c` `pick`; the menu lists the GPUs (`CFG_LIST_GPUS`) when there are two or more | not proven: one GPU | not proven: needs a PC with two GPUs |
| `audio-output` | `runtime/audio/adsp.c` `adsp_register` | `settings-next-start` | partly: `audio-layout` reads each value; `audio-adsp` mixes for stereo and 5.1 given the layout directly |
| `keyboard` | `runtime/input/input.c` `input_start` | `settings-next-start` | not proven |
| `keyboard-map` | `input.c` `input_start` (`pad_keyboard_new`), `pl_buttons.c` (the keys' icons) | `settings-next-start` | partly: `input-maps` reads a map's text; `settings-players` shows a map that does not read refused |
| `face-buttons` | `pad_sdl.c` (at the start), `input.c` `input_player1_look` | `settings-next-start` | partly: `input-look` |
| `button-glyphs` | `pl_buttons.c`, when the game first asks for the fonts; `auto` then follows the device in use | `settings-next-start` | partly: `services-pl`, `services-pl-parts`, `services-pl-live` |
| `vibration` | `npad.c`: npad's copy, set by its applier, read at each rumble; `pad_hd.c`'s copy (HD rumble) | `settings-next-start` | `settings-live-rows`; `input-hid-service` (with vibration off no rumble value reaches the test's pad); `input-hd-routing` (off: every controller given the neutral value at once, RenHDrum off) |
| `hd-rumble` (live since plano-14 V3) | `pad_hd.c`: its copy of `vibration` and `hd-rumble`, set by its appliers, read each round of the gamepads thread (2 ms) | `settings-next-start` | `settings-live-rows` (the menu's change and Restore reach the copy, `vibration` too); `input-hd-routing` (with a fake bridge: off lets the controller go and turns the bridge off, on takes it again) |
| `rumble-strength` (plano-14, 2026-12-09) | `rumble.c`: its copy, set at the start and by its applier, read at each round of plain rumble | `settings-next-start` | `settings-live-rows` (the menu's change and Restore reach the copy; a value off the slider's steps refused); `input-rumble` (0 keeps the motors still, 200 % doubles the drive) |
| `hit-vibration`, `hit-vibration1`..`4`, `hit-vibration-strength1`..`4`, `hit-vibration-charge` (plano-44, 2026-12-30) | `hit_vibration.c`: its copies, set at the start and by their appliers, read when a pulse starts | `settings-next-start` | `settings-live-rows` (an applier each); `input-hit-vibration` (the switch off, a player's off or 0 %: no pulse; 50 %: half; player 2's off leaves the others). Not proven in a match |
| `hit-triggers` (plano-44, 2026-12-30; off by default) | `hit_triggers.c`: its copy, read each round of the gamepads thread | `settings-next-start` | `input-hit-triggers` (off: nothing sent, RenHDrum's own; on: the bytes of the load, the shakes and the release, on the right controller and trigger; a refusal asked again), with a made-up sink. In the owner's matches of 2026-12-30 the first version did nothing (HD Haptics+ was off) and the second was felt, but on both triggers at any hit; this one moves only the trigger the shot is made with and has not been felt yet |
| `pad-speaker`, `pad-speaker-hits`, `pad-speaker1`..`4` (plano-45, 2026-12-30; `game` by default) | `pad_speaker.c`: its copies, read each round of the gamepads thread | `settings-next-start` | `input-hit-speaker` (each mode, `mine` and `all`, a player's switch) with made-up sounds and a made-up controller; `audio-hit-sounds` for the samples. Not heard on a controller yet |
| `player1`..`player4` | `input.c` `read_players` | `settings-next-start` | partly: `input-players`, `settings-players` |
| `language` | `system_settings.c` `settings_language`, once | `settings-next-start` | `services-language`, `services-application` |
| `menu-language`, `menu-size` | `ui_main.c`: the menu's appliers | `settings-next-start` | `ui-appliers` (size); `ui-menu` (texts in the language set); every language of `assets/strings/languages.tsv` (2026-12-11, branch `menu-languages`): `ui-glyphs` (each character in a shipped font, a CJK one in the language's own), `ui-menu-fit` (every page's texts fit, at 3 menu sizes in 5 windows), `ui-wrap` (where CJK and Korean lines break), the launcher's `texts::tests`; the pages drawn with `--ui-render --menu-language=<code>` and looked at, not in the game |
| `vk-indirect-draws` | `vk_exec_indirect.c`: `vk_indirect_set`, at each indirect draw | `settings-next-start` | `ui-appliers` |
| `vk-viewport-fix` | `vk_exec_draw.c`: `vk_viewport_fix_set`, at each draw's viewports | `settings-next-start` | `ui-appliers` |
| `vk-mem-trim` | `vk_mem.c`: `vk_mem_trim_set`, at each sweep | `settings-next-start` | `ui-appliers` |
| `vk-prewarm` | `vk_pipe.c` `vk_pipe_cache_load`, at the back end's start (the key list read, the prewarm's threads started) | `settings-next-start` | `gfx-vk-prewarm` (2026-12-08): with 1 the listed pipelines are made before the draws and the draws take them; game runs on three routes with 0 and 1 (`../dev/reference/vk-pipelines.md#made-ahead`) |
| `vk-temporal-facts` | `vk_backend_make` reads the first frame at startup (0 disables the census), `vk-temporal-frames` the count (default 600) | `gfx-vk-temporal-facts`; `gfx-vk-view-replay` (census on: same seven pictures as off) | See [Temporal census](#temporal-census). |
| `vk-serial` | `vk_sync.c`: `g_vkcfg.serial`, at each job | `settings-next-start` | `ui-appliers` |
| `vk-unwritten-inputs` | `vk_pipe.c` `stage_module` (a static copy at the first program) | `settings-next-start` | not proven |
| `vk-pools-lazy` (0, 1, 2 since 2026-12-11; on and off before) | `vk_pool.c` `vk_pool_made` (a copy at each back-end start's first pool) | `settings-next-start`; `settings-old-types` (an earlier file's `true` and `false` read as 1 and 0) | partly, 2026-12-11 on branch `pool-import` (RTX 5080): `gfx-vk-pools-*` (2: the helper, a pool used or finalized before and during its import, many threads, restarts), `gfx-vk-replay-pools-lazy` and `gfx-vk-pools-same-bytes` (0, 1 and 2 give the same bytes). 2 (the default since 2026-12-11) in the game: 3+3 runs of the court route, RTX 5080 only (`../dev/reference/vk-memory.md#lazy-import`) |
| `vk-pool-run-break` (since 2026-12-12; default 1 since 2026-12-22) | `mem_init` reserves the fixed regions at start (16 MiB pieces on Windows; Linux unchanged) | `settings-next-start` | partly, 2026-12-12 on branch `run-break` (Windows 11, RTX 5080, NVIDIA 621.47): every self-test with each value; `memory-pool-blocks` (the guest's view over three pieces), `memory-blocks-twin` (divided against one reservation, run by the gate whatever the value), `memory-block-fallback`, and `gfx-vk-import` under validation (one import over a checked boundary, a GPU fill on both sides). Three alternating game pairs on the Academy clay court on 2026-12-14: Controls had 4 guest intervals above 25 ms per divided run and 20-24 with whole reservations. Other GPU vendors and Linux not tested ([the measurements](../dev/reference/memory.md#bounded-reservations), [the imports](../dev/reference/vk-memory.md#bounded-host-imports)) |
| `vk-mirror-ahead` (since 2026-12-12; default 0) | `vk_pool.c` `decide`, at each back-end start's first pool; `vk_pool_present` at each present job | `settings-next-start` | partly: `gfx-vk-pools-ahead-first`, `-budget`, `-freed`, `-early`, `-lazy`, `-held`, `-off` and the fourth pass of `gfx-vk-replay-mirror-sync` (the first job copies none of a pool made ahead, rewrites after the fill drawn as written, the budget per present, a pool finalized while queued, with early and with `--vk-pools-lazy 2`, the presents held while the import helper has work, off unchanged). In the game (2026-12-12, RTX 5080, the Academy clay court route, set on the command line, not through the menu): the court's first frame's GPU time about halved; the Controls screen's regression found and fixed (the fills held while the import helper imports); the pairs are in `../dev/reference/vk-memory.md#mirror-ahead` |
| `vk-tex-prefetch` (since 2026-12-11) | `vk_tex_prefetch.c` `vk_tex_prefetch_start`, at each back-end start | `settings-next-start` | partly, 2026-12-11 on branch `tex-prefetch` (RTX 5080, NVIDIA 621.47): `gfx-vk-prefetch-*` (1: the same pictures as the first-use path for ASTC and BC with levels and layers, bytes changed by the CPU or the GPU before the first use, a pool finalized before and during a helper's work, contents never used given back, the budgets, restarts; 0: nothing queued, no helper). In the game, 2026-12-11, commit 523f399, court route, two runs each: the worst frame entering the court 539-586 ms with 0 and 209-244 ms with 1, GPU memory about 18 % higher with 1, no device loss; default 1 since then by the owner's choice (`../dev/reference/vk-formats.md#prepared-ahead`). Other vendors not tested |
| `hid-batch` | `hid_shmem.c` `hid_shmem_batch` (a static copy) | `settings-next-start` | not proven |
| `perf-monitor`, `perf-position` | `ui_main.c`: the monitor's level and corner, set by their appliers; the frame ring turned on with the level (`perf_frames_enable`) | `settings-next-start` | `ui-appliers`; `perf-place` (the corners) |
| `ipc-yield` | `kern_ipc.c`: the kernel's copy, read once per IPC request | `settings-next-start` | `settings-live-rows` |

The rows `players` (the players' page), `amiibo` (the amiibo page), `hd-rumble-settings` (the HD rumble page: its
options are RenHDrum's, kept in `renhdrum.ini`; `ui-hd-page`, `input-hd-page`) and the keyboard's keys page are links
with no value of their own. `vk-translate` and `vk-validation` lost their rows in plano-23 stage 1 (tools of a
development PC, `../dev/reference/settings.md#the-advanced-tab`): `ui-appliers` checks they have none; a
`settings.toml` line for either is kept and warned about, never read.

## Could become live

The rows that still apply after a restart, and why: `vk-device` (the device),
`vk-unwritten-inputs` (programs already compiled), `vk-pools-lazy` (pools already imported), `vk-tex-prefetch` (its
helpers and queue start with the back end), `hid-batch` (a change
between a batch's start and its end would leave the shared memory's batch open), `audio-output` (the sink is opened
for its layout), `language` (the game reads it once), the players, the keyboard and its keys, `face-buttons`,
`button-glyphs` (made into devices and fonts at the start). What the live rows
leave as it was when they change: `../dev/reference/vk-backend.md#settings-applied-at-once`.

## Present pacing

Ran 2026-12-09 and 2026-12-10 (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11, monitor 2560x1440 at 164.55 Hz with VRR,
window 2405x1353, route `serve`, window 99 to 133 s, tree 743698a). `precise-wait` (3 runs a side): 34, 48 and 142
pictures over 17 ms against 196 to 260 with `precise-wait=0` and 211 to 699 on 34769be; kept, default on.
`present-mode`: the gain over 34769be is this together with mailbox; mailbox alone is inside the run-to-run spread; on
2026-12-10 one `auto` run (748 pictures over 17 ms) was above every FIFO run (503 to 612), so the default is `fifo`.
`precise-wait` was not shown with FIFO (precf 612 / 544 / 503 against fifo0 591 / 628). `late-frame=now` showed frames off the 60 Hz grid far more often than the console's rule in every
comparison and `low-latency=on` measured a 31.7 ms budget, over one period: both removed (`vk-present.md#measured`,
`../research/present-modes.md#what-v2-measured`).

`slot-phase` (2026-12-10, branch `slot-phase`, `avx2`, main menu route of plano-17, 80 s runs): the row changes where
the slots sit. Its effect, from the runs' logs and frame tables (frames from 2700): with `follow` the log counts 3,183
to 3,254 slots moved earlier, 792 to 799 later and 261 to 336 kept on the grid, and 313 to 316 presents shown a target
after themselves (`fixed`: 13 to 81 a little late, no such line); the wait from GPU done to shown, p50 7.58 and
7.92 ms against 9.61 to 15.45 with `fixed`. Those runs had the monitor off, so whether it is better was not judged:
plano-17's acceptance (pre-registered: press to picture, the slot's wait, spacing, the serve route) needs the
observer of a monitor that is on, and the default stays `fixed` (`../dev/reference/frame-pipeline.md#measured-slot-phase`).
Through the menu in the game: not proven (the live change is proven by `ui-appliers`).

### Provider display slots

Windows no-game self-tests, 2026-12-12, worktree based on `c1db5fa`. The simulated clock sweeps 101 press phases over one 60 Hz logic tick, with 2 ms
from read to guest present, 4 ms to GPU completion and a fixed console blank 16 ms after present. Predicted
median press to WSI is 26.333 ms off, 14.333 ms for the former work-done path and 16.333 ms with the host grid.
Those values depend on the assumed input and console phases. The model omits driver blocking and physical scanout.

**Coordinator A/B.** On the i9-11900K / RTX 5080, driver 621.47, use the same focused 2560x1440 borderless
115 s grass-court Free Play route and save as the 1256c7a measurement. Alternate three pairs with
`--frame-link 1 --present-mode fifo --slot-phase fixed --precise-wait 1 --low-latency-boost 0` and
`--low-latency off` / `--low-latency auto`. Rebuild the generated SDK with this lifter for the first-read marker.
Confirm Reflex and the actual FIFO swapchain in the log.
Count successive successful distinct `flip.ns` intervals over 25 ms in the final 20 s, including the p1/p99.
For all linked presses compare the median from `tools/gfx/frame_link.py` and check the number of presses and lost rows.
Join `window_frame` to the Vulkan table's `frame`; inspect `provider_slot_ns`, `slot_phase_ns`,
`slot_slack_ns`, `slot_misses`, `slot_replaced`, `slot_expired` and `present_to_done_ms`. Off should have zero provider
deadlines, replaced and expired pictures. After a hitch the `draw -> flip` of the next presses should be back at the
steady 10-12 ms (match) at once, with a few repeated pictures at most.

Success requires counts back at the paired off level (historically 3/3/3, versus 3/205/199 for old Auto), and a
clearly lower Auto press median in every pair (target at least 4 ms under off, historically 24.0 to 28.2 ms).
A regular schedule with uneven WSI calls points to downstream contention. Regular WSI with visible judder calls
for a display measurement. Record VRR state at the panel. Measure mailbox/immediate separately, and count excess
holds above the intended 33.33 ms cadence in 30 fps scenes. Real hardware acceptance is pending.

## Frame link

Advanced → Diagnostics → Trace input to picture (`frame-link`, default off, restart). Windows no-game verification
uses `--selftest=present-frame-link` and `uv run python -m unittest tests.test_frame_link`. The synthetic stream's
20,000 fixed-clock steps produce 16,000 pictures, 4,000 skipped draws and one extra flip of the same picture.
Every scheduled slot, fence value and signalled flag matched with tracing off and on. The Windows self-test passed
40,009 checks. Of 20,000 synthetic changes, 10,000 were presses. Their sample-to-flip p10/p50/p90 were
1.000/1.000/17.667 ms on the simulated clock.
Trace columns and interpretation are in [Frame link](../dev/reference/frame-pipeline.md#frame-link).

Game A/B pending. Use paired scripted menu and serve routes, FIFO, fixed slot phase and precise wait in both runs.
Keep the same save, focus, display and script timing. Expect the same game events and order, including menu
selections, the serve, contacts and score. The matched median press latency should be within 1 ms and the count
of picture intervals over 25 ms should show no repeatable increase. Use the same external input-to-desktop
measurement on both sides. Inspect whether the first HID consumption precedes the first queued NVN work in each
scene. Report uncertain or incomplete associations separately. If ordering varies, the match needs a more specific
boundary before using these IDs for latency markers. Slot counts or present frequency alone cannot establish
simulation speed.

## Temporal census

Advanced → Diagnostics → Trace from frame, default 0, restart. Windows no-game checks on 2026-12-12,
worktree based on `d76682b`. The writer fixture covers a delayed start, vertex Position inputs, depth clears,
two rectangles and a late HUD sharing depth. The offline fixture covers per-pass fractions, consecutive frames,
a planted previous matrix and incomplete files. The 14-language row passed `ui-menu-fit`.
The follow-up no-game Windows fixture checks the draw reason column, resolved bank and index-attribute
masks, read-only helper calls, phi nodes and loop refusals. An oversize bank snapshot still has a resolved
position in the same draw. The Python fixture reads both TSV headers, merges changing cascade rectangles
and ranks unknowns by program. The original 120-frame Free Play measurement is in
[Rendering](../dev/game/rendering.md#free-play-grass-match). The same section gives the follow-up capture's reason counts.
The possible-input writer adds bank byte intervals, resource bindings and the three exact masks with an
independent reason. Its Windows no-game fixtures exercise condition-selected bank reads, a loop-carried
palette row, Function and Private storage, shared pointer formals, a branching helper, and a texture fetch, plus review attacks: a component stored through an access chain, OpSelect, OpCopyMemory, a pointer chosen by a condition, shuffles and inserts, a variable written in a loop, an early return, an out parameter, a Private variable written under a branch in a helper, Position written only by a helper called under a branch, per-lane Position stores, and an unknown opcode. Each keeps its bank or gives up with a reason.
The Python reader compares both sets per program and accepts the two earlier headers. On the 120-frame
grass route starting at frame 6,300, acceptance requires fewer than 5% unresolved draws, a reason for each,
and identical pictures with recording on and off.
On the Windows i9-11900K / RTX 5080, NVIDIA 621.47, all seven synthetic `gfx-vk-view-replay` pictures had equal
SHA-256 hashes with the census at 0 and 1 (since the review of the same day, `gfx-vk-view-replay` itself runs the
game capture again with the census on and compares its seven PNGs byte for byte with the run with it off, and the
census file must exist). Game acceptance, disabled-path timings, Linux and other GPUs await
measurement. Routes and expected counts are in [Rendering](../dev/game/rendering.md#temporal-census-by-screen-family).

### Variable refresh

**Simulated only, 2026-12-12**, Windows no-game build based on `b939f3e` with stage 2 applied.
`present-vrr` uses the same guest calls and ordered GPU completions in both runs, one 14 ms frame in 16
amid 8 ± 0.5 ms frames at 60 Hz. After 64 warm-up frames, the fixed provider grid showed 1,065 pictures,
replaced 71 and missed 71 slots. Declared VRR showed all 1,136 with zero grid misses or replacements.
Median simulated press-to-flip was 21.49 ms fixed and 18.70 ms declared. The endpoint is WSI handoff.
The 40, 48, 60 and 166 pictures/s cases exercise host delivery around a model 48–165 Hz output.
Panel activation, physical spacing, low-framerate compensation and tearing are unmeasured.

**Coordinator pass, 164.55 Hz monitor.** Record commit, date, CPU/GPU/driver, OS/compositor, connector, panel range,
mode Hz, resolution, colour format, focus and effective presentation policy. Use the same warmed executable, quality
and `slot-phase=fixed` throughout, with generation off. Start with low latency off. Confirm active variable scanout
on the focused panel with its OSD/driver indicator and a known sequence. Compare `vrr=off` and `on` under FIFO on
that output, then compare FIFO and MAILBOX with VRR on. Include fixed 60 Hz as a control. Run at least three
alternating pairs, then the owner's normal settings. Repeat the FIFO pair with `low-latency=auto` to isolate the grid.

- Menu: 30 alternating left/right presses at 0.8–1.15 s intervals per run. Record p10/p50/p90 to the first
  visible change using the same observer and region. Compare p50 per pair. Report frame-link press-to-flip and
  grid misses separately. Mark any covered or sleeping-window run invalid.
- Court: use the tournament serve route; record distinct-picture intervals in matched stable 30 s windows,
  p99 and counts over 17, 25 and 33 ms. Success at 60 pictures/s requires **at least 95% within 16.67 ± 1.0 ms**,
  **no increase above 25 ms in any pair**, and **press p50 within +1 ms of control**. Confirm zero provider-grid
  misses for declared VRR. Check focus/windowed versus borderless and SDR/HDR separately. Record floor/ceiling
  crossings separately. Desktop capture and WSI timestamps alone cannot certify physical scanout.

No display measurements for this row on Windows, X11, Wayland/XWayland, gamescope or Steam Deck.

## The menu in Longshot's style (plano-50, 2026-12-30)

`menu-look-vk.txt`, twice, on the title screen: windowed 2405 x 1353, Vulkan, Brazilian Portuguese, a scripted
controller, a copy of a save, an empty config folder. Pictures of the window (`PrintWindow`).

| What | Seen |
|---|---|
| The menu opens, the tabs Display, Graphics and Interface, the controller's icons in the hint bar | as in the `--ui-render` pictures, over the game's black picture |
| A section closed with A | its rows gone, its arrow turned |
| `menu-size` Large, then Medium | drawn at once; `cfg: menu-size = large (menu)` at 41.63 s, `medium` at 43.94 s |
| The performance monitor chosen from its open list | `cfg: perf-monitor = fps (menu)`; its head under the banner |
| Restore tab, Cancel focused, A | the question in the card; nothing restored: `settings.toml` keeps `perf-monitor = "fps"` |
| Closed with B | the title screen goes on; 0 atlas restarts, exit 0 |

Not tested in the game: the mouse, the keyboard, a click on a list's line, the menu during a match, the players' page, HD
rumble's page, the controller applet's new strap guide, error and notice screens, the preparing view, full screen, Linux.
