# docs/tested

What was run on which machine, GPU and driver, and the result. A device or system not listed here is not tested.
Each row gives the date of the tree it ran, and the commit where one is named: the first rows are older than the
repository's history. Rows before 2026-12-11 name the two CPU
builds the project had then (`avx2` and `noavx2`); since that day it builds one, x86-64-v3 (decision 0016).

## Graphics (phase 5c, the Vulkan back end)

[Court coverage and rendering](courts.md) records the 2026-12-18 match checks, GTAO comparisons and moving-line tests.

| Date | Machine | GPU, driver | System | What ran | Result |
|---|---|---|---|---|---|
| 2026-12-07 | i9-11900K, 64 GB | RTX 5080 (discrete), NVIDIA 621.47, Vulkan 1.4.357 | Windows 11 Pro 10.0.26200 | every self-test, both CPU variants (`avx2` 64 tests / 2,197 checks, `noavx2` 64 / 2,176; 0 failed); `gfx-vk-replay` in import, mirror and copy pool modes under the validation layer | pass; 0 validation messages |
| 2026-12-07 | same | same | same | a 600-frame capture of the boot replayed (`replay.md#measured`), with the validation layer and with synchronization validation | right picture at frame 599; 0 messages |
| 2026-12-07 | same | same | same | the route to the main menu (`docs/dev/game/routes/main-menu-vk.txt`): title movie, title screen, practice court, main menu with its cards | right (screenshots kept under `build/`); 60 fps in movie, title and menu, 59.9 on the court (`vk-present.md#measured`) |
| 2026-12-07 | same | same | same | the same route under `--vk-validation 1` (`routes/main-menu-vk-validation.txt`, 9,152 frames: every scene) | 0 validation messages |
| 2026-12-07 | same | same | same | the route with `--vk-pools copy` (the fallback for drivers without host import) | right; the court at 50.4 fps (`vk-memory.md`) |
| 2026-12-08 to 12-10 | same | RTX 5080, NVIDIA 621.47 | same | plano-8 batch A: the self-tests `gfx-vk-window-closed`, `gfx-vk-cache-autosave`, `gfx-vk-shader-by-key`, `gfx-vk-view-ids`, `gfx-vk-pipe-keys`, `gfx-vk-prewarm`; the practice, tournament and adventure routes with each new switch off and on (`vk-pipelines.md#made-ahead`); the boot capture replayed with each switch off and on; the practice route under `--vk-validation 1` | pass; 0 validation messages; the replay's pictures the same with every switch value. AMD, Intel and integrated GPUs, and Linux: not tested for these changes |
| 2026-12-10 | same | none needed (made-up capabilities) and RTX 5080, NVIDIA 621.47 | same | plano-20 batch 2 (`vk-caps.md`): self-test `gfx-vk-caps` (39 checks, both CPU variants), `tests/test_sm86_needs.py`, the whole gate incl. `gfx-vk-replay` under the validation layer (the default vertex binding stays 16 here; storage-image rows both yes) | pass. No game run; AMD, Intel, integrated GPUs and Linux: not tested for these changes (the uniform-range log, a 16-binding device and a real driver's answers need the hardware) |
| 2026-12-10 | same | RTX 5080, NVIDIA 621.47 | same | the court's dark patch (base `1d21dee` with this change, `vk-caps.md#viewport-limits`): Free Play's walk-on with Mario, every frame 5000-5900 shot at 2560x1440, before (run r4), with the pushed correction (r6) and with `--vk-viewport-fix 0` (r7); the self-tests `gfx-vk-spirv`, `gfx-vk-viewport-fix` (also under `--vk-validation 1`); the position rewrite on the 7,016 vertex, geometry and tessellation evaluation translations, each result through `spirv-val --target-env vulkan1.3` (Vulkan SDK 1.4.363); the gate, both variants | share of dark court pixels on the 17 frames after the walk-on's camera cut: 68-71 % in r4 and r7, 6-12 % in r6; r6 logs no viewport kept inside the limits, 0 pipelines failed; `gfx-vk-viewport-fix` fails with the correction forced off and passes with it, 0 validation messages; 7,015 variants valid, 1 refused (the fan-out geometry program, which has its own correction); the gate passed (142 self-tests in each variant, 0 failed). AMD, Intel and integrated GPUs, and Linux: not tested for this change |
| 2026-12-07 | same, WSL 2 (kernel 6.18.33.2) | llvmpipe (Mesa 25.2.8, LLVM 20.1.2), Vulkan 1.4.318, software | Ubuntu 24.04, clang 18.1.3 | the Linux build, both variants (143 objects each, no warnings; libvpx the distribution's, `build.md`); every self-test (64 each, 0 failed), run again on the final tree, `gfx-vk-*` on llvmpipe (pools read in place: Linux has no write tracking) | pass; `--vk-pools copy` stops with its advice, as designed |

On 2026-12-10 (same Windows PC and driver, base `dadc17f`), the launcher resumed the playable Adventure prologue
from a local save copy. PLUS opened the return-to-menu dialog. Before the formatted-blit fix the background was red
and blue. After it, the court, trees and player remained visible through the blur for the rest of the run.
The Vulkan replay test also reads back the packed colour channels after the conversion.

On that machine and base revision, the practice-court load uploaded 557.57 MiB in its longest frame. That frame
took 3.19 s on the previous binary and 3.56 s with serial ASTC selected on the new binary. Two automatic-decoding
runs took 2.52 and 2.29 s. Pipeline cache state varied across the four runs. The serial and automatic runs on
the new binary each created two pipelines in that frame. A separate pixel comparison checked every decoded
slice before upload. The ASTC worker self-test also passed on Ubuntu 24.04 in WSL with one, two and eight lanes.

On the same base and PC, removing the page-residency query from texture uploads reduced the practice-court
presentation gap further. Four fresh-save runs used the same warm pipeline cache, automatic ASTC decoding and
the offscreen Vulkan renderer. The 557.57 MiB load frame made two pipelines in every run.

| Run order | Time between presents at court entry | Replay recording | Time from first present to this frame | Peak process working set |
|---|---:|---:|---:|---:|
| Direct read 1 | 690 ms | 409 ms | 37.82 s | 3328 MiB |
| Previous build 1 | 2699 ms | 2603 ms | 39.49 s | 3417 MiB |
| Previous build 2 | 2333 ms | 2173 ms | 39.04 s | 3377 MiB |
| Direct read 2 | 615 ms | 382 ms | 37.52 s | 3328 MiB |

The end-of-run account reported 937 and 941 MiB resident in the GPU-only texture pools in the previous build,
and 943 MiB in both direct-read runs. The grass court, player, net and tutorial text were visible in both builds.

The regression case in `gfx-vk-replay` samples a prefilled texture from a pool without CPU access. Two Windows
diagnostic builds reported zero resident bytes for memory queries. The old upload path returned a zero pixel.
The direct read returned the expected `0x71717171`. The delivered launcher ran the replay with Vulkan validation
(44 checks passed, zero validation messages). Ubuntu 24.04 under WSL ran the replay on llvmpipe in import mode
(42 checks passed).

During an additional Adventure check, one launch stopped at the previously recorded SDK startup race
(`sdk+0x149c70`). Another reached a Windows access violation executing address zero on a worker that had
logged `ExitThread`. After moving the exit jump target to host TLS, the Windows thread self-test passed in
20 independent processes, plus one Ubuntu 24.04 WSL run (34 checks each). The rebuilt launcher opened the
playable Adventure prologue using a save copy. Pressing PLUS showed the return dialog with the scene visible
through the blur. The run reached its 78 s limit and exited normally. These checks cover the worker exit path.
The separate SDK startup race remains open. [Thread behaviour](../dev/reference/threads.md#leaving-guest-code).

A final smoke run through the rebuilt launcher, including the thread fix, reached the practice court and
reported a 469 ms present gap at the 557.57 MiB upload. The paired comparisons above are the performance baseline.

Free Play on the same build and PC, singles on the hard stadium court, Mario and the standard racket against
Donkey Kong. Captures every 15 frames showed the camera behind Mario, his run and jump, landing and close-up.
His shirt, shorts and the court retained their colours in the inspected frames. The reported partial black
material remains unreproduced in this scene. The shader log still lists the known untranslated compute program
`2e1f4f9c`. The run does not establish a link between that omission and the reported material.

The RTX 5080 is the only Vulkan device on the Windows PC; llvmpipe is the only one in its WSL. The game itself was
not run on Linux: phase 5c's brief asked for the Linux build and the self-tests there.

## Controllers (phase 9)

The test PC (i9-11900K, RTX 5080, Windows 11 Pro 10.0.26200) has no gamepad connected: two DualSense controllers are
paired with it by Bluetooth but were off, and SDL 3.4.22 saw 0 joysticks in every run of 2026-12-07. No real gamepad
of any family was run. "Synthetic" means a device description written in the self-test (`input-families`: name,
vendor and product ids, type, button labels, sensors, rumble, lights, identity, as SDL would report them), taken
through the controller table, the mapping and the npads; it checks this project's code, not SDL's drivers nor the
device.

| Family | Real device | Synthetic description (2026-12-07, every self-test passing) |
|---|---|---|
| Switch 2 Pro Controller | not tested | 057E:2069: FullKey, A on the east button, ZR from the trigger, sensors, HD rumble routed to RenHDrum's source |
| Joy-Con 2 (L), (R), pair | not tested | 057E:2067, 2066, 2068: JoyDual with their sides, device types 0x10, 0x20, 0x30, sensors, rumble |
| Switch Pro Controller | not tested | 057E:2009: as the Switch 2 Pro Controller |
| Joy-Con (L), (R), pair | not tested | 057E:2006, 2007, 2008; and the Joy-Con model (`input-joycons`: pair, split by the Single mode, merge, a lone Joy-Con, the refusals) |
| DualSense, DualSense Edge | DualSense by USB, 2026-12-09 (plano-14 R1, below): HD rumble through RenHDrum as player 1, closed at exit; its buttons not pressed | 054C:0CE6, 0DF2: FullKey, shapes by position (east is A), sensors, HD rumble, light bar |
| DualShock 4 | not tested | 054C:09CC: FullKey, sensors, plain rumble on its motors, light bar |
| DualShock 3 | not tested | 054C:0268: FullKey, no sensor (six-axis unconnected), rumble, player lights |
| Xbox One / Series | not tested | 045E:0B12: FullKey, A by label (south), no sensor, HD rumble routed |
| Xbox 360 | not tested | 045E:028E: FullKey, no sensor, plain rumble |
| Steam Deck / Steam Controller | not tested | 28DE:1205: FullKey, sensors, rumble |
| Generic gamepad | not tested | 0079:0006 (standard), 057E:2073 (GameCube), 1234:5678 (unknown type): FullKey; the fallback mapping line (`input-maps`) |
| Keyboard | run in the game (K1, below): keys posted to the window, not typed on a keyboard | the default keys and `keyboard-map` changes (`input-maps`), feeding player 1 and as a player of its own (`input-players`), chosen for player 3 (`input-choices`) |

Also run on the test PC: SDL3.dll and renhdrum.dll load beside the program, SDL's gamepad layer starts (0.03 to 5.03 s,
measured), `--list-controllers` prints the keyboard line only (no gamepad), 1.32 to 1.33 s.

Game runs of 2026-12-07 (`avx2`, `--gpu vulkan`, windowed, the RTX 5080 above):

| Run | Input | Result |
|---|---|---|
| K1 | the keyboard alone, its keys posted to the game's window as the window's own key messages (`WM_KEYDOWN` / `WM_KEYUP` to that window only: no hook, no injected system input, the focus not taken) | the title screen, the five first-visit cards, the main menu's highlight moved by the arrows and by D, Modo realista's question opened with L (A) and closed with K (B). The window's message path, the keyboard map, the npad and the game were exercised; Windows routing a physical key press to the focused window was not |
| M1 | one pad script (`input.md#pad-scripts`) | the main menu, Jogo livre, the rules screen; stopped at the rules' confirmation by `nfp:user` (not answered yet: `input.md#known-problems`) |
| D1 | four pad scripts | four npads (No1 to No4, FullKey), doubles chosen on the rules screen; stopped at the same point |

No match was reached, so serving and a rally were not tested.

### Vibration and RenHDrum (plano-14, branch `controls-fix`)

The same PC, 2026-12-09 and 10, `avx2`, `--gpu vulkan`, windowed. The owner's DualSense was connected by USB for R1
(`--list-controllers`: `DualSense`, gyro yes, vibration `hd`, battery 100, wired) and by Bluetooth for R2; nothing
else. Self-tests on every change (both variants, the gate); `input-rumble`, `input-hd-routing`, `input-hd-page` and
`ui-hd-page` are synthetic (no device, a fake RenHDrum bridge and option table).

| Run | Build | Input | Result |
|---|---|---|---|
| R1 | V1, V2 and V4 (before the V2 commit) | the route `main-menu-vk.txt` as player 2's pad script, the DualSense chosen as player 1 (`--player1`), `--seconds 85` | `hid: npad No1: DualSense`, `npad No2: Pro Controller (script)`; RenHDrum took the DualSense 0.03 s after it connected (`renhdrum: on (dualsense usb)`, its audio stream opened on the first attempt, 4 channels at 48 kHz) and the log said `RenHDrum plays player 1's DualSense`; 30,184 vibration values played to it in 85 s; at the end `RenHDrum lets ... go` and `input: 1 gamepad closed at exit, 59 ms after the stop was asked`. Whether the vibration felt right was not checked (nobody held the controller) |
| R2 | 8f17b50 (run on the working tree that became that commit), 2026-12-10 | the DualSense by Bluetooth this time (`--list-controllers`: `DualSense`, gyro yes, vibration `hd`, battery 85, wireless) chosen as player 1, a pad script as player 2 opening the menu on the title screen: Controls, HD rumble off, on again 6 s later, then the HD rumble settings page | `renhdrum: on (dualsense bluetooth)` at the start (37 haptics reports a second, 0 failed); off: `cfg: hd-rumble = 0 (menu)` and `RenHDrum lets DualSense ... go: it rumbles plainly` 6 ms later, the tab's HD rumble settings row hidden; on: RenHDrum took it again 1.6 ms after the change, 37 reports a second, 0 failed; the page showed "DualSense (Bluetooth): HD rumble", in use DualSense (Bluetooth), HD Haptics+ at 100 %; 22,022 vibration values played, the controller closed at exit 21 ms after the stop. Felt by nobody |

Owed to the owner: the same switch in a match, holding the DualSense: off, a hit felt as plain rumble; on again, a hit
felt as the fine buzz.

Not tested on hardware: plain rumble on a real motor controller (no Xbox, DualShock 4 or generic pad on the PC), a
second controller that RenHDrum could drive (one DualSense), the Switch Pro Controller's exit from its full-report
mode (no Pro Controller). Not run with Steam open (V6): Steam was not running on the PC and was not started on the
owner's desktop; SDL 3.4.22's source says a controller cannot appear twice (`../dev/reference/input.md#hd-rumble`).

### The controller applet

plano-14 C1, 2026-12-10: the same PC (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11 Pro 10.0.26200), `avx2`, `--gpu
vulkan`, windowed, `--gamepads 0 --keyboard off`, a copy of a save past the tutorial; the runtime of 8f17b50 (the runs
were made on the working tree that became that commit, the first one before 54a34c2's fix). Self-tests
`applet-library`, `applet-controller` (five scenarios through the IPC, without the SDK's front: the front's own read
of the shared memory is covered by the game runs only), `ui-applet-screen`, `input-hid-service` (the npad condition).

| Run | Route | Result |
|---|---|---|
| C1a | `routes/controller-applet-confirm-vk.txt`, before the hold-type fix (54a34c2) | 5.0 s after the controller went away the game called `nn::hid::ShowControllerSupport` and ended, exit 75 (2202-0710), before any request to the applet: the hold type was not in the shared memory (`../dev/symptoms.md`) |
| C1b | the same, with the fix | the game asked for 1 to 1 players (single mode), take over on, styles 0x1f, no explain text, 5.0 s after the controller went away; the Controllers screen showed one card ("Press a button on a controller to join"); the press at 118 s filled it ("Switch Pro Controller", the bar lit, "Everyone in"); A at 121 s: `confirmed: 1 player, the first on npad 0`, focus back to 1, and the match went on (the replay, then Mario's serve). 712 frames of the screen drawn |
| C1c | `routes/controller-applet-cancel-vk.txt` | the same request; B at 121 s: `canceled: 1 player, the first on npad 0` (result 2), focus back to 1, and the match went on (the replay, then Mario's serve) |
| C1d | `routes/controller-applet-close-vk.txt` | the window closed at 114 s while the applet waited: message 4 reached the game, which answered it (UnlockExit) after 2 ms from its other thread; exit 0 6 ms after the close, no watchdog |

Integration on 2026-12-10 (bf1b0bf, same Windows PC, launcher with the confirm route, windowed Vulkan, FPS monitor
enabled, isolated save and settings): the scripted disconnect at 104 s opened controller support at 109.25 s.
The reconnected controller confirmed player 1 at 121.39 s. The UI drew 712 applet frames, the game resumed and
exited normally at the time limit. The runtime loaded all six rebuilt fonts from the launcher's build folder.

After the selection screen was redrawn, the same route ran with the patched SDL3 and the menu in Portuguese.
Window captures showed an empty numbered slot with Concluir grey at 115 s, the controller present with Concluir
active at 119.5 s, and the court again at 126 s. The applet reported confirmation at 121.35 s. Input came from
the route script. Both installed Windows variants exported all three RenHDrum scheduling functions; Switch 2
controller vibration over USB still needs a real controller.

Not seen in a game run: the request for 2 to 4 players (Free Play and doubles were not driven to a lost controller),
the strap guide (not entered), take over off; those are the self-tests' only. Owed to the owner: a real controller
joining by its own press (the runs used the pad script's controller, turned off and on).

### SDL3 with libusb (plano-14 C2)

2026-12-10, the same PC and driver, `avx2`, `--gpu vulkan`, windowed; the runtime of 403b241 with the C2 build
(`SDL3.dll` built by `tools/build/deps.py` from SDL 3.4.22's source with libusb 1.0.29 loaded at run time; committed
with these rows). The owner's DualSense by Bluetooth, nothing else. No Switch 2 controller is on the PC: SDL's Switch
2 driver did not read a device in any run.

| Run | Input | Result |
|---|---|---|
| C2a | the build's checks (`deps.py` `build_sdl3`) | the configuration loads `"libusb-1.0.dll"` by name (`SDL_LIBUSB_DYNAMIC`); `llvm-objdump -p SDL3.dll` lists no libusb import; the DLL has SDL's Switch 2 driver (its hint name); 65 s to configure and build |
| C2b | `--list-controllers` | the same lines as with the official DLL: the keyboard and `DualSense`, gyro yes, vibration `hd`, wireless; SDL's gamepad layer up in 0.11 s |
| C2c | R2's pad script (Controls, HD rumble off, on again, the page), the DualSense as player 1, `--seconds 62` | as R2: `renhdrum: on (dualsense bluetooth)`; off: `RenHDrum lets DualSense ... go` 11.7 ms after `cfg: hd-rumble = 0`; on: taken again 1.6 ms after; 21,816 vibration values played; the gamepad closed at exit 13 ms after the stop. At 20 s the process had `SDL3.dll`, `libusb-1.0.dll`, `WinUSB.dll`, `hid.dll` and `renhdrum.dll` loaded (`tasklist /m`) |
| C2d | `libusb-1.0.dll` moved away; `--list-controllers`, then the DualSense as player 1, `--seconds 20` | the same controller lines and start (0.10 s); in the run `renhdrum: on (dualsense bluetooth)`, the gamepad closed at exit 16 ms after the stop; no `libusb-1.0.dll` or `WinUSB.dll` in the process: SDL runs without it |

Owed to the owner, with a Switch 2 Pro Controller (or Joy-Con 2) by USB cable: what `--list-controllers` shows (a
`Switch 2 Pro Controller` line, a generic gamepad, or nothing), whether Windows needed a driver for it, its buttons,
and HD rumble on it as player 1 (RenHDrum's Switch 2 Pro engine, marked experimental by RenHDrum).

### What to check with a real controller

For each family, with the controller connected (by cable first, then wireless where it has it) and the game's window
in front. The game's log is in `build/logs`; `mtf-recomp --list-controllers` lists what is connected.

Every family:

1. `--list-controllers`: one line for it, with the family of the table above, `gyro` and `vibration` as in
   `docs/user/controllers.md#controller-families`, a battery percent when wireless.
2. Start the game: the log has `input: <family> (...) [<identity>]: style of ...` and `hid: npad No1: ... (FullKey)`
   (Joy-Cons: `JoyDual`).
3. Title screen: the button printed A (Xbox: bottom; PlayStation: circle, the right one; Nintendo: the right one)
   starts; in the menus the stick and the d-pad move, B goes back (Xbox: right; PlayStation: cross; Nintendo: bottom).
4. A match: the triggers act as ZL and ZR, the bumpers as L and R; the controller vibrates on hits (HD rumble: a fine
   buzz on the families marked so, on player 1's controller only).
5. The player light shows player 1 (DualSense: one player LED; DualShock 4: the light bar's player colour; Nintendo
   controllers: the first LED).
6. Unplug it (or turn it off): `hid: ... disconnected`, `hid: npad No1: no controller`; plug it back: No1 again.
7. With a second controller: `--player1 <the second one's identity>` makes it player 1 even when it connects second.

Per family:

- Joy-Cons: both connected are one line, `Joy-Con pair`; one alone is `Joy-Con (L)` or `(R)`. In a mode where the game
  gives each player one Joy-Con, the log says `SetNpadJoyAssignmentModeSingle` and each Joy-Con, held sideways, plays
  with its stick and SL / SR.
- Switch 2 controllers: what `--list-controllers` shows by USB and by Bluetooth (expected: by USB a `Switch 2 Pro
  Controller` or `Joy-Con 2` line when Windows' WinUSB driver is on the controller, by Bluetooth not as a Switch 2
  controller; `docs/user/controllers.md#notes-per-family`), and whether a driver had to be set up.
- DualShock 3 on Windows: with Sony's driver or DsHidMini installed by the player, a `DualShock 3` line; without, no
  line and `input: ... cannot be opened` or nothing in the log (the game plays as with no controller).
- Xbox: `gyro no`; on an Xbox One S, `vibration hd`.
- Steam Deck: in Steam with Steam Input on, the line names Steam's virtual pad; with it off, `Steam Deck`.
- A generic pad: the log line `has no mapping in SDL's database` with its fallback mapping, if SDL does not know it;
  the face buttons as `docs/user/controllers.md#other-gamepads` says; a corrected line in `--gamepad-mappings` fixes
  them.

## Fonts

The project's own font set and button icons (decision 0011, `docs/dev/reference/fonts.md`), branch `own-fonts` on main
28ef2f6, `avx2`, on the test PC above (i9-11900K, RTX 5080, NVIDIA 621.47, Windows 11 Pro 10.0.26200). No gamepad was
connected in any run: `button-glyphs=auto` was seen choosing the keyboard and, on 2026-12-23, changing during the run
between the keyboard and the scripted Pro Controller; the other families were forced with the option.

| Set | In the game | On the specimen sheet only |
|---|---|---|
| `nintendo` | 2026-12-08, Vulkan: the title screen's "Aperte L + R" with our L and R icons (`--gamepads 0`, a pad script) | |
| `playstation` | 2026-12-08, Vulkan: the title screen with L1 and R1 (`--button-glyphs playstation`) | |
| `keyboard` | 2026-12-08, Vulkan: the title screen with the Q and O key caps (`--button-glyphs keyboard`); null graphics: chosen by `auto` with no gamepad, after a 0.56 s wait | the d-pad and stick clusters (four small keys) |
| `xbox` (`label` and `position`), `xbox360`, `dualshock3`, `steam`, `generic` | not seen | `build/fonts-specimen.png` (`tools/fonts/specimen.py`), 2026-12-08 |
| every set | | the face buttons, the sticks, the d-pad and its directions, + and -, HOME, capture (the title screen shows only L and R) |

The game's own screens on the route to the main menu show icons only on the title screen; the five first-visit cards
and the main menu show none (run of 2026-12-08, `--button-glyphs playstation`, 57.8 fps on the main menu).

Languages (2026-12-07, null graphics, 30 s each on `routes/main-menu-new-save.txt`, a scratch trace of the font engine
not kept): ja, ko, zh-Hans and zh-Hant: every `LoadFont` of the set returned error 0 (168 to 170 loads each of MTFR
Sans, MTFR Buttons and the language's font); pt-BR the same in its runs. Their text was not looked at on the game's
screen; on the specimen sheet a line in each of the 14 languages draws with no missing glyph.

The set as changed on 2026-12-09 (branch `fonts-match`: the console's text metrics, coverage and icon boxes) was seen
on the comparison sheets and the specimen sheet only (`fonts.md#comparing-with-the-console`), not in the game.

To check with a real controller of each family: start with it connected and see the log line `pl: button icons:
<family> (<layout>) for player 1's <controller>` and the title screen's L and R in its style (Xbox LB and RB,
PlayStation, Steam and generic L1 and R1).

## Settings (plano-7 M1, M3)

Each setting of the menu, where its module reads it and what proved its effect: `settings.md`; the game runs that
change them through the settings menu (V-Sync, full screen, the Advanced switches, vibration, language and restart,
Restore tab, the menu's own rows) and the game's pause while the menu is open.

## Tournament pool lifetime

Windows 11 Pro 10.0.26200, Core i9-11900K, 64 GB, RTX 5080, NVIDIA 621.47, Vulkan 1.4.357, 2026-12-10.
Local changes on `8f1eb9b`, Windows AVX2 build. Each 290 s run started with its own copy of the same tournament
save, settings directory and warm pipeline cache. The same timed controller inputs loaded the court twice and
returned to the main menu each time. Captures covered both matches at 2560 × 1440. The end-of-run memory report
was taken in the menu before shutdown. Frame intervals come from `shown_ms` during play at 105–122 s and 225–242 s.

| Measurement | Control | Pool release | Pool release and staging trim (default) |
|---|---:|---:|---:|
| Driver-reported device-local VRAM at the menu, MiB | 3,316.8 | 1,580.8 | 1,497.2 |
| Texture allocations at the menu, MiB | 2,609.4 | 415.5 | 343.1 |
| Of those, storage classified as a finalized pool, MiB | 2,251.8 | 1.0 | 1.0 |
| Vulkan host memory mapped for staging and arenas, MiB | 272 | 336 | 192 |
| Windows process private commit, MiB | 7,470.9 | 5,762.2 | 5,544.0 |
| Windows process resident working set, MiB | 2,683.5 | 3,021.9 | 2,662.8 |
| NVN GPU address window high-water mark, MiB | 5,711.2 | 2,325.9 | 2,338.9 |
| FPS in the two matches | 60.0 / 60.0 | 60.0 / 60.0 | 60.0 / 60.0 |
| Shown frame time p99 in the two matches, ms | 18.75 / 17.10 | 17.40 / 17.28 | 17.78 / 18.27 |
| Shown frame time p99 over the full route, ms | 25.40 | 28.73 | 23.52 |

The control used `--tex-release 0` and the previous 32 MiB spare policy. The middle run enabled pool release with
that policy. The final run also confined the idle reserve to one backing allocation per kind. It freed 2,517
texture images (2,186.9 MiB cumulatively) and reused 1,271 GPU address ranges. Each column represents one run.
Process working set includes the game's resident pages, so its change differs from the change in driver allocations
and private commit. The five captures per run showed the menu and both matches with the court, characters and HUD.
Animation timing varied between runs. The synthetic replay checked specific pixel values before and after reuse.

Under Windows Vulkan validation the retirement replay checked pixels across address reuse in import, mirror and copy
modes. In WSL Ubuntu 24.04, llvmpipe (Mesa 25.2.8), the address-window, texture-retirement and free-range tests
passed in both x86-64 variants. The general replay passed its pixel checks. With validation enabled it also reported
`VUID-vkCmdBlitImage-dstImage-02000` for the packed-float blit destination on llvmpipe with texture release on
and off.

## Video settings and skipped work

Windows 11, i9-11900K and RTX 5080 (621.47), Mario Tennis Fever 1.1.1. A controller script changed FXAA off
and on in the Portuguese Graphics menu. It then saved handheld mode, 720 lines, and automatic scene scaling off.
The next launch read all three from the isolated settings file and the composite sampled 1280×720 into 1280×720.

- Real boots created three window textures at each requested 16:9 height: 720, 900, 1080, 1440, 1800, 2160,
  2880 and 4320. In an 8K tournament the actual scene texture and output were both 7680×4320. The unscaled 8K
  capture showed both players, the net, court markings and HUD. The display used for the test was below 8K.
- At the game's default output, AM reported operation/performance 1/1 docked and 0/0 handheld. The composite
  sampled 2560×1440 docked. Handheld with automatic scene scaling sampled 1920×1080 into 2560×1440. Turning
  automatic scaling off there gave 2560×1440 into 2560×1440.
- A 6,500-frame tournament replay used exactly the same GPU submissions, inputs and camera in both FXAA modes.
  At frames 4,800, 5,200, 5,500 and 5,900, 11.47–12.58% of pixels changed. The three separately tested intro-movie
  frames were identical and both intro replays reported zero Vulkan validation messages.
- In the two live tournament runs at default resolution, graphics draws skipped: 0 each. Compute dispatches
  skipped: 4,491 and 3,952, all without a usable compute shader. The translator reports an indexed texture handle
  for program `2e1f4f9c…`. The same run called `ResetCounter` and `SetRenderEnableConditional`, unimplemented
  commands reported independently at exit.
- The DualSense settings test covers a saved Haptics+ value and a reset. Both disable the synthesized trigger
  effects and leave the ordinary haptics switch available. This check uses a mock controller.
- Both Linux x86-64 builds passed the menu applier, haptics page, monitor model and golden display, VI and
  handheld AM self-tests in WSL. The live graphics measurements used Windows.

## Network base services (batch E stage 1)

| Date | Machine | System | What ran | Result |
|---|---|---|---|---|
| 2026-12-12 | i9-11900K, 64 GB | Windows 11 Pro 10.0.26200, llvm-mingw clang | self-tests `network-nifm` (46 checks), `network-ntc` (12), `network-sockets` (58), `network-descriptors` (127, TCP and UDP over real loopback sockets), `network-resolver` (16), `network-ssl` (26); the whole gate (203 tests, 209,918 checks, 0 failed), tree ecffabc plus the docs | pass |
| 2026-12-12 | same, WSL 2 | Ubuntu 24.04, clang 18.1.3 | `plat_linux_socket.c` compiled with `-Wall -Wextra` (no warning); the services and `test_network.c` syntax-checked for Linux; a scratch program (not kept) over `plat_socket.h`: UDP datagram on loopback, EAGAIN, off-link send and connect refused with 101, EADDRINUSE, ENOPROTOOPT | pass. The Linux self-test build (`network-*` inside the whole runtime) was **not run**: that WSL has no numpy and no skia-pathops (`build.md#known-problems`). The game's online menu was not opened on either system |

## Not tested

- Every gamepad family on a real device (the controller table above), and the button icons `auto` chooses for each
  (Fonts above).
- AMD and Intel GPUs (discrete and integrated), on any driver: nothing on the default path is NVIDIA-only (the
  capability table tests features, not vendors: `docs/dev/reference/vk-caps.md`), but no run proves it.
- A driver without `VK_EXT_external_memory_host`: the copy mode was run by forcing it on NVIDIA.
- A driver whose depth format lacks `BLIT_SRC` and `BLIT_DST` (the capability row `depth-blit` "no"): there an
  upscaler's quality below native renders the scene at the output size (`vk-caps.md`, row `depth-blit`); only the
  RTX 5080's "yes" was seen.
- A GPU whose subgroups cannot be 32 lanes running the game (llvmpipe has 8 lanes; it ran the self-tests only).
- Steam Deck, macOS (MoltenVK), ARM PCs.
- Linux running the game; Linux with a hardware GPU.
- The settings menu with a real controller (Plus and Minus, the prompts' icons, the hold), and on a PC with two GPUs
  (the GPU list): the runs drove it with a pad script and the keyboard.

## Mode sweep, 2026-12-22

Windows 11, i9-11900K and RTX 5080 (621.47), Mario Tennis Fever 1.1.1, one scripted Pro Controller, pt-BR. Screens
were looked at, one run each.

- Missions (the tower) and Trial games (the ring shot): from the main menu into their matches; the pictures look right.
- Realistic mode: before, it stopped at the controller applet, and no swing reached the game. After, with
  `realistic-swing-vk.txt`: the applet, the rules, the match, a serve, a rally, a lost point and the replay.
- Not tested: Realistic mode with a real DualSense, Pro Controller, Joy-Con or DSU server, held by a person; night and
  snow courts.
