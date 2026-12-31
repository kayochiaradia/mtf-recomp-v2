# Input (hid)

## What it is

The game's controllers: the `hid` service (`nn::hid::IHidServer` and the interfaces it hands out), its shared memory
in the console's format, the players on the npads, and the devices behind them: pad scripts, the keyboard of the
game's window, and the computer's gamepads through SDL3, each made a Switch controller from one controller table.
The SDK's own `nn::hid` code runs lifted and reads the shared memory as on the console; nothing of `nn::hid` is
overridden. Players' guide: `docs/user/controllers.md`; what was run on which device: `docs/tested/README.md`.

## How it works

### Devices

A device is a `PadDevice` (`runtime/input/pad.h`): what it is to the console (`kind`: a whole controller, a left or
right Joy-Con, a pair of Joy-Cons), how many motion sensors it has, its vibration (none, plain rumble, HD rumble), the
colours the console reports for it, and four calls: `sample` (its state at a time), `vibrate` (one actuator's value),
`set_player` (the player number to light). Every device is an adapter behind this seam; the core never names a
device family.

| Device | File | What it is | Joins |
|---|---|---|---|
| pad script | `pad_script.c` | a Pro Controller driven by a script ([Pad scripts](#pad-scripts)); sensor flat at rest, no actuator | a player of its own, in the order of the `pad-script` option |
| keyboard | `pad_keyboard.c`, `pad_map.c` | a Pro Controller from the window's keys ([The keyboard](#the-keyboard)); no sensor, no actuator | feeds player 1 (default), a player of its own, or off |
| gamepad | `pad_sdl.c`, `pad_gamepad.c`, `pad_map.c` | what the controller table's row makes it ([Gamepads](#gamepads)) | a player of its own as it connects |

`input.c` makes the devices of a run from the options (`input_start`, called by the composition root before the game
boots) and reports at exit (`input_stop`).

### The shared memory

0x40000 bytes (`SharedMemoryHolder::Attach`, `sdk+0x65a1f0`), handed out by `IAppletResource` command 0 and mapped
read-only by the SDK (`runtime/input/hid_shmem.c`). Its format is this SDK's own
`nn::hid::server::InitializeSharedMemoryFormat` (`sdk+0x659a80`), read instruction by instruction: every lifo's
capacity is 17 (the input detector's 16 entries: 2), everything else zero. The device lifos start at 0x0, 0x400,
0x3400, 0x3800, 0x4c00, 0x4e00, 0x5000, 0x3e000 and 0x3ba00 (in the Switch 1 layout switchbrew documents, the first
four are the debug pad, touch screen, mouse and keyboard; the format code does not name them); the input detector's
entries at 0x5200 (16 of 0x80); the npad condition at 0x3e200.

The npad condition (switchbrew names it, with no fields) is what this SDK reads instead of asking `hid`: the Joy-Con
hold type at +8, valid once the byte at +0xc is set (`nn::hid::detail::GetNpadJoyHoldType`, `sdk+0x640160`; otherwise
it returns 2202-0710 and `nn::hid::GetNpadJoyHoldType` aborts). Every front of the controller applet calls it before
anything else (`ShowControllerSupport`, `sdk+0x6805b0`), so the console's `hid` has it set by then. When the console
sets it was not found (no source documents the condition's writer); `hid.c` publishes the hold type there when the
npads are activated (`ActivateNpad`, `ActivateNpadWithRevision`: the SDK's npad accessor activates them as it attaches
to the condition, `sdk+0x63fd14`) and at each `SetNpadJoyHoldType`, our choice: the earliest point at which the game
can read it, so it never sees the flag unset once it uses npads. +0 and +4 (the last active npad and its flag) are read only by `hid::system`'s
`GetLastActiveNpadController`, which this game does not import; they stay zero.

Npad *i* is at 0x9a00 + *i* x 0x5000 (`NpadSharedMemoryAccessor::Attach`, `sdk+0x63fd14`); No1..No8 are 0..7,
Handheld (0x20) 8, Other (0x10) 9. In an npad: the style set at +0, the assignment mode +4, the full-key colour
`{attribute, main, sub}` at +8, the Joy-Con colours `{attribute, left main, left sub, right main, right sub}` at +0x14
(attribute 0 Ok, 2 no controller), seven style lifos of common states at +0x28, 0x378, 0x6c8, 0xa18, 0xd68, 0x10b8,
0x1408 (full key, handheld, Joy-Con pair, left, right, Palma, system ext; 0x350 bytes each, entries of 0x30), six
six-axis lifos at +0x1758 (full key), 0x1e60 (handheld), 0x2568 and 0x2c70 (a pair's left and right Joy-Con), 0x3378
(left), 0x3a80 (right), 0x708 bytes each, entries of 0x68; the device type at +0x4188, system properties +0x4190,
button properties +0x4198, battery levels at +0x419c (full key or pair), +0x41a0 (left), +0x41a4 (right).

A lifo is a 0x20-byte header `{?, capacity at +8, tail at +0x10, count at +0x18}` and its entries `{u64 sequence,
state}`. The SDK's reader (`GetNpadStates`, `sdk+0x640540`) takes the entry at `tail` and those before it, retries
while an entry's sequence is odd or changes under it, and wants consecutive states' sampling numbers to differ by
one. So a write makes the sequence odd, writes the state, makes it even, then moves `tail` and `count`.

A common state is `{u64 sampling, u64 buttons, i32 left x, y, right x, y, u32 attributes}`: NpadButton bits 0..15
(A B X Y, stick clicks, L R ZL ZR, + -, the d-pad), 16..23 the sticks' directions (left stick left, up, right, down,
then the right stick's), 24..27 the rails (left SL, SR, right SL, SR); attributes: 0 connected, 1 wired, 2 left
Joy-Con connected, 3 its cable, 4 right Joy-Con connected, 5 its cable.

### Sampling

A host thread (`npad.c`, "hid sampler") runs a round every 4 ms: each device's `sample` once (a gamepad's is the
reading its own thread took last, [Gamepads](#gamepads)), then one entry into each of the seven style lifos of every npad that has ever had a
controller, all with the same sampling number. The lifo of the style the npad shows gets the buttons and sticks with
its attributes; the others get idle entries. Hid sets the stick-direction bits itself, past half of a stick's travel,
and holds a stick inside its circle (a device whose axes each reach full tilt keeps its direction at the rim). A late
host does not burst catch-up samples. The 4 ms period is not measured on a Switch 2 ([Known problems](#known-problems)).

### A sample when the game reads

`input-on-read` (off by default: not measured in the game yet). The gamepads are read every 2 ms and hid's rounds are
4 ms apart, two timers that know nothing of the game: when its step reads the controller, the newest sample holds a
state 0 to 6 ms old. With the option, the read itself makes the sample:

1. The generated `nn::hid::GetNpadState` calls `npad_read` with its npad id at its entry, on the game's thread.
   (The call is to be `recomp/gen.py`'s, beside the latency mark. Until the program is generated with it, the option
   changes nothing the game sees, and the log says so at exit.)
2. `npad_read` asks the gamepads thread for a reading (`gp_ask`): the thread's 2 ms wait ends, it calls
   `SDL_UpdateGamepads`, reads every open gamepad and answers. The scan for new devices comes after the answer.
3. `npad_read_at` makes a sampling round under npad's lock, and the lifted reader takes that sample as the newest.

**The wait** is 1 ms at most, polled for 0.2 ms and then slept in 0.1 ms turns (a sleep's own lateness, about 0.4 ms on
Windows, comes on top). SDL's round is far shorter than that, and a step has 6 ms at 165 steps a second; waiting longer
would cost the frame more than the age of the sample costs the player. A thread that has not answered in 1 ms is
stuck in SDL or not scheduled: from then on no read waits until it answers, so a stalled SDL costs the game one
millisecond once, and the log says for how long it was not read. No lock of ours is held while waiting, and the guest
thread keeps its virtual core, as for a millisecond of computing: taking a core back has no bound.

**Shared rounds.** A reading or a round made for a read less than 0.5 ms ago serves the next read: four players read in
one step cost one. The keyboard, pad scripts, the DSU server and Switch 2 controllers over Bluetooth have nothing to
wait for: the round takes their latest state as every round does.

**Sampling numbers** stay consecutive: both kinds of round count under the same lock, and time never goes back between
them. **Motion samples** come from the 4 ms rounds only, every 5 ms as before.

**Presses.** `GetNpadState` gives the newest sample only, so a tap that comes and goes between two reads would be
overwritten; more rounds make that more likely, not less. `npad.c` (`Presses`) keeps, for each npad:

| Bits | Set | Cleared |
|---|---|---|
| `kept` | a button that a round finds pressed and the round before did not | by a read of that npad, which has them in its sample |
| `taken` | by that read | by the first read of the next step (2 ms or more after the first of this one), or 20 ms after the last read |

A sample shows the buttons held, `kept` and `taken`. So a press is in every sample until its own player's read has had
it, stays for the other reads of the same step, and is gone in the next step's. A read of player 1 does not use up
player 2's press. An npad not read for 100 ms keeps nothing. Presses made while the menu or an applet has the
controllers, over a change of the window's focus or on a controller that left are dropped. What is not kept: a button
let go and pressed again between two reads reads as held.

### Players

What the console's hid does for an application (`npad.c`): the application sets the styles it supports (this game:
0x1f, FullKey, Handheld, JoyDual, JoyLeft, JoyRight) and the npad ids (this game: Handheld, No1..No4), then activates
npads. A controller that connects takes the lowest free supported npad of No1..No8 in a style it supports, in the
order the controllers came; one that goes away leaves its npad empty. Each change signals the npad's style-set update
event. `DisconnectNpad` turns the npad's controller off until a button of it is pressed (held buttons do not count);
a waiting controller takes the npad meanwhile. `SwapNpadAssignment` swaps two npads' controllers (both events).
Setting fewer npad ids sends the players past them to wait. The controller applet
(`services.md#the-controller-applet`) reads the players as they are (`npad_players_now`: who is on No1..No8, each
one's controller family, every controller's buttons) while it holds the game's reads (`npad_applet_hold`: the game's
samples carry no buttons or sticks); with take over off it disconnects No1..No8 first, as `DisconnectNpad`. Its
confirmation (`hid_npad_keep_players`) leaves out the players past its maximum until their controller reconnects or
the next applet; with a maximum of one their buttons feed player 1.
A feeder (the keyboard by default) adds its keys to No1's controller, or is No1's controller when it has none; it is
never a second player. When No1's own controller goes away and no waiting controller takes its place, the feeders
wait for a key, as `DisconnectNpad` leaves a controller: No1 shows no controller, so the game asks for one through
the controller applet as on the console (which has no keyboard), and a key press makes the keyboard player 1 again.
Taking No1 at once hid every disconnection from the game (the owner's run of 2026-12-10: a DualSense turned off
mid-run, no applet).

The player number a device shows (player lights, a light bar's colour) is its npad's, 1..8; a split pair's is the
lower of its two.

### Joy-Cons

As the console does (nxnative `docs/reference/services.md`, "Joy-Cons as dual or single npads", "Controls on an
emulated single Joy-Con"): a Joy-Con reports its buttons, stick and motion in its own upright frame; the game turns
them for the way it is held (`SetNpadJoyHoldType`, kept for its getter). Each npad has an assignment mode, Dual by
default:

| On the npad | Dual mode | Single mode |
|---|---|---|
| a pair (both Joy-Cons) | JoyDual: one player | `SetNpadJoyAssignmentModeSingle`: the pair splits; the Joy-Con named (left by default) stays, held sideways (JoyLeft or JoyRight), the other takes the lowest free supported npad, sideways too (`...WithDestination`, command 133, answers `{moved, its npad id}`) |
| one Joy-Con | JoyDual with that side only | JoyLeft or JoyRight |
| two single Joy-Cons merged | JoyDual | the one not named leaves for the lowest free npad |

`MergeSingleJoyAsDualJoy(a, b)` joins a left and a right single Joy-Con into a JoyDual player on `a` (the halves of a
split pair become one entry again). A Joy-Con's npad takes only its own side's controls: a left one never shows A or
ZR. This SDK's `nn::hid::MergeSingleJoyAsDualJoy` (`sdk+0x64d890`) returns quietly on 2202-0601 and 2202-0602 and
aborts on any other failure; this runtime answers 2202-0601 for npads that are not one single Joy-Con each and
2202-0602 for two of one side (which case gets which is an assumption, [Known problems](#known-problems)); two empty
npads: success, nothing done.

### A gamepad as a Joy-Con

The motion mode ("Modo realista") supports JoyLeft and JoyRight only (styles 0x18) and asks for one Joy-Con held
upright. On the console no other controller plays it, and here a gamepad stayed at the controller applet. PC first: a
whole controller that gives motion, from its own sensor or [a DSU server](#motion-from-a-dsu-server), is a right Joy-Con
while the application supports JoyRight and not FullKey (`stand_in`, `npad.c`), and a Pro Controller again after. Its
stick is whichever of the two is tilted further, or the d-pad; L, ZL, minus and the left stick's button press R, ZR, plus
and the right stick's. Its motion is the sensor's as it is: both devices use the same frame (flat, face up, top edge
away from the player). The button icons stay the gamepad's. A controller without motion stays out, as on the console.

Before, 2026-12-22: the mode stopped at the controller applet with a Pro Controller. After, with a scripted one whose
motion follows a turning arm (0.5 m, 0.35 to 0.5 turns in 0.2 to 0.25 s, at most 8 G): through the menus into a match,
a serve, a rally, a point and its replay. A person with a real controller: not tested.

### What each controller shows

Written at each change and each round (battery and charging follow the device), `npad.c` `identity`:

| Style | Device type | Colours | System properties | Battery |
|---|---|---|---|---|
| FullKey | 1 (FullKey) | full key: Ok, the device's main and sub; Joy-Con: no controller | ABXY oriented, +, -, d-pad; charging (bit 0) and powered by cable (bit 3) | +0x419c |
| JoyDual | 0x10 left, 0x20 right, 0x30 both | full key: no controller; Joy-Con: Ok, each side present | ABXY, d-pad, - with a left Joy-Con, + with a right one; per side charging (1, 2) and powered (4, 5), the dual bits when either is | per side (+0x41a0, +0x41a4), the left one's at +0x419c |
| JoyLeft / JoyRight | 0x10 / 0x20 | as JoyDual, one side | SL/SR oriented, then - and d-pad (left) or + (right) | its side's |

Battery levels are nn::hid's 0..4 (SDL's percent: 0-12 % 0, 13-37 % 1, ... 88-100 % 4); a device with no reading
(wired, or unknown) reads full. A Pro Controller's colours are 0xFF323232 / 0xFFE6E6E6, a Joy-Con's 0xFF828282 /
0xFF0F0F0F: the library reports no colours ([Known problems](#known-problems)).

### Six-axis sensors

Handles are `{u8 style index 3..7, u8 npad id, u8 device 0..2, 0}`: FullKey one sensor, JoyDual two (device 0 the left
Joy-Con, 1 the right), JoyLeft and JoyRight one. The device of the styles with one sensor is not 0 for all: this SDK
says 2 for FullKey and Handheld (0x00020003, 0x00022004), 0 for JoyLeft (0x00000006), 1 for JoyRight (0x00010007),
read in a run of 2026-12-22. Until then only 0 was taken, so no motion reached the game but a pair's. `StartSixAxisSensor` starts the lifo of the handle; every 5 ms
(nxnative's spacing, not measured here) a started lifo of the style the npad shows gets a sample `{delta time,
sampling number, acceleration (G), angular velocity (revolutions/s), angle (revolutions), direction (3x3), attributes}`
in the console's units ("Modo realista"): the accelerometer reads -1 G on z lying flat, face up; turning left about z
is positive. The angle and direction are integrated from the gyro and corrected by the accelerometer (`motion.c`, the
Mahony filter ported from mkw-recomp: `THIRD_PARTY_NOTICES.md`); a stop and start resets them.

- A device with the sensor: its reading of that round (a pair's right Joy-Con is its second sensor), converted from
  SDL's terms (x right, y up, z toward the player, m/s² and rad/s): console acceleration = (-x, z, -y) / 9.80665,
  angular velocity = (x, -z, y) / 2π (`pad_map_motion`). A round without a reading reads flat at rest (0, 0, -1 G),
  IsConnected set.
- A device without it (an Xbox pad, the keyboard, a generic pad, a DualShock 3 whose library reports no gyro): the
  samples keep coming, numbered, with IsConnected clear and nothing measured. An inference from switchbrew's
  attribute and from emulators' behaviour, not read from the console ([Known problems](#known-problems)).

`SetGyroscopeZeroDriftMode` (Loose, Standard, Tight) is checked and kept; the zero drift itself is the filter's.

### Motion from a DSU server

`dsu-motion` (off) gives a device without the sensor the motion a DSU server sends (`pad_dsu.c`; the protocol is
Cemuhook's, served over UDP by DS4Windows, BetterJoy, SteamGyroDSU and phone apps). A device with its own sensor keeps
it. Player N reads the server's slot N - 1; the reading goes the way of a gamepad's, and one older than 200 ms counts
as no motion (IsConnected clear, as without the sensor). Buttons and sticks are never read.

The client asks for every slot once a second on a thread that exists while the setting is on, and follows a change of
`dsu-server` at once. The sockets are the project's (`plat_socket.h`): this PC and its own network, nothing beyond. A
packet with a wrong length, sum, version or slot, or a value that is no number or past what a sensor gives, is dropped.
The protocol, its axes and the request a second come from mkw-recomp (`THIRD_PARTY_NOTICES.md`).

Not tested: a real server.

### Vibration

`GetVibrationDeviceInfo` answers what a console's controller has for the handle: a linear resonant actuator per side
(device 0 left, 1 right). `SendVibrationValue(s)` (201, 206, 214) reach the device of the handle's npad when the
handle is of the style the npad shows: JoyLeft's handle is the left actuator, JoyRight's the right, JoyDual's per side.
`vibration=0` plays nothing (the values are taken as on a console with vibration turned off in its settings); turned
off while playing (the menu: it is live) it also gives every controller the console's neutral value on both sides at
once, so a vibrating controller stops now (`npad.c` `on_vibration`; RenHDrum's checklist, item 3).

What a device plays:

- HD rumble (RenHDrum 0.9.1, Windows): the values as they come (two bands of amplitude and frequency per side), in
  RenHDrum's Switch 2 mode (`rh_set_switch_gen(2)`), on the Pro Controller (USB and Bluetooth), the Switch 2 Pro
  Controller (USB, experimental), the DualSense and DualSense Edge, and the Xbox One S (RenHDrum's list), for
  every player ([HD rumble](#hd-rumble), with its limits). `hd-rumble=0` turns it off; so does RenHDrum's own
  `HOS_RENHDRUM=0`.
- Plain rumble (SDL's two motors, every other controller with motors): [below](#plain-rumble).
- None (the keyboard, pad scripts, a controller without motors): `IsVibrationDeviceMounted` still answers as for the
  console controller the npad shows; the values are counted in the exit report.

`runtime/input/pad_gamepad.c` (`vibrate`, `sample`), `rumble.c`, `pad_hd.c`, `pad_sdl.c` (`hd_vibrate`, the
bridge's calls behind `pad_hd.c`, the host hooks RenHDrum's bridge calls: `hos_log`, `hos_now_ns`, `hos_sdl_init`).

### Hit vibration

The game is almost still in the hand during a rally (`docs/dev/game/controls.md`). The runtime adds a short pulse of its
own to the controller of the player whose racket touched the ball, on by default, one switch for all and a switch and
a strength for each player (`notes/plano-44-vibracao-dos-golpes.md`). The pulse's numbers are ours, not the game's: starting points, to be
settled by playing.

**What is read** (`match_events.c`). The generated code calls `match_events_step` before the return of the match's
step, `NRO+0x10652C0` (`recomp/versions.py` `MATCH_STEP_SITES`), on the game's thread, with the addresses of the
players, the match's state, its rules and the list of balls. Every step compares the state with the step before's
(`match_events_scan`, a pure function); nothing of the game is written. Offsets and names: `docs/dev/game/match.md`.

- **A hit**: the first ball's count of hits went up by one during a rally or a serve. It carries who hit, that
  player's npad, the type of shot, the ball's speed as the game shows it, the charge at the step the swing began (the
  game's own counter runs on until the contact), a serve's rating (kept from the step it was set, 8 or 9 steps before
  the contact) and whether the ball carries a Fever shot.
- **A charge that filled**, once a charge.
- No event: the computer's hits; the replay of a point, which counts the hits again; a phase other than play, and the
  first step after one; a count that jumped; a hitter out of range or without a controller; the game's own Vibration
  option off; an online session (whether the game plays a step twice online has not been measured).

Each reader has a ring of 32 events of its own (`MatchReader`). A full ring drops the newest and counts it.

**What is played** (`hit_vibration.c`, called by `npad.c` under its lock). `npad.c` takes the events at each round
(4 ms) and at each vibration value the game sends, and starts the pulse on the device of the hitter's npad, both
sides. A new pulse replaces the one playing.

A hit has a **power** from 0 to 1: the least of its class, more by the ball's speed (from 48 km/h, all of it at 160),
and more for how it was hit: a full charge 0.25, a charge let go earlier up to 0.15 by its length, a double tap of the
button 0.08, 0.10 a step of a serve's rating. The **strength** is 0.12 + 0.88 x power, times the player's, and the
length 30 + 90 x power ms: whole for its first third, then dying away.

| Shot | Power: least, by speed | Low note's share | Notes |
|---|---|---|---|
| Fever shot | 1, 0 | 0.80 | 80 and 200 Hz, twice, 150 ms apart |
| smash | 0.80, 0.20 | 0.80 | 90 and 220 Hz |
| serve | 0.35, 0.45 | 0.75 | 100 and 250 Hz; the best one a second, high tap at 140 ms |
| flat | 0.30, 0.45 | 0.75 | 100 and 250 Hz |
| topspin, and a type nobody listed | 0.22, 0.45 | 0.60 | 130 and 280 Hz |
| slice | 0.14, 0.40 | 0.40 | 160 and 350 Hz |
| at full reach | 0.05, 0.15; half of the rest | 0.30 | 160 and 380 Hz |
| lob, drop shot | 0, 0.15; half of the rest | 0.30 | 160 and 320 Hz |

A charge that filled is one touch of 25 ms at 0.20, at 320 Hz.

**The strength is what the controller plays, not what it is sent** (`hit_vibration_amp`, `PadDevice.vib_law`).
RenHDrum 0.9.1 plays an amplitude `a` of a Switch 2 game on a DualSense as `min(1, 3.5 a^0.75)` (its `src/nx2.rs`),
full from 0.19 on, and the two notes together never above 1. The first version sent 0.07 to 0.65, which that rule made
0.7 to 1.0: the owner felt no difference between a lob and a smash (2026-12-30, 34 hits). So each controller's rule is
undone before the value is sent: the DualSense's, plain rumble's (`1.3 a^0.6` at its default strength,
`rumble_motor`), and nothing on RenHDrum's other controllers. On motors a pulse is also 1.6 times as long and never
under 0.30, for them to turn.

**With the game's own values.** Each band plays the stronger of the two, with that one's frequency. With no pulse the
game's value reaches the controller bit for bit, and with the options off nothing here acts. While a pulse plays, the
rounds send it; the last send puts back the game's last value, or the neutral one when that value is older than
250 ms.

**Options.** `hit-vibration` turns all of it off, the charge's touch included; under it `hit-vibration1`..`4`,
`hit-vibration-strength1`..`4` and `hit-vibration-charge`, all live. The rows need the capability `hit-vibration`: the
generated code has the site (`GAME_MATCH_STEP_SITES`, `loader.md#the-game-glue`), so a game version without a row in
the table shows none.

**In the log.** One line a pulse (`hid: pulse:`, the first 600 of a run): the shot, its speed, its charge, the strength
and length, and the amplitudes sent. The exit report counts the events, the refusals and each player's pulses.
`MTF_DIAG_MATCH_EVENTS=file` writes a line for each event and each refused edge, with its reason and the delay to the
controller; `MTF_DIAG_VIBRATION_LOG=file` (`vibration_note.c`) each value of the game's that is not still, with the
game's step.

### Charging on the triggers

`hit-triggers` (off by default): a player's L2 or R2, on a DualSense, gets harder while that player charges a shot **with
it**, and shakes at the hit that shot becomes. A shot by any other button moves neither trigger, and one trigger's shot
never moves the other. `hit_triggers.c`, on the gamepads thread, reads the charges held (`match_events_hold`) and the
match's events:

- **charging**: a resistance over the whole pull, from 1 to 7 of 8 as the charge grows, 8 when it is full, with a
  shake of 50 ms at that moment;
- **the hit**: a shake at 30 Hz, its strength (1 to 8) and length (60 to 150 ms) mostly by the charge: a lob and a drop
  shot are soft hits in the hand (above), and at their strength the trigger would hardly move;
- **otherwise**: free, sent twice, 100 ms apart (SDL does not say when a write was lost). The end of a point, a pause
  (no step of the match for 250 ms), our settings menu or a library applet over the game (the match steps on behind it),
  the option off and the exit all let go. With another window in front the controllers read as let go, so the charge ends
  by itself.

**Which trigger.** The one the shot was made with, told in `match_events.c` from the buttons the player holds
(`MatchEvent.buttons`): a trigger counts only while the game gives it the lob or the drop shot
(`docs/dev/game/controls.md#l-r-zl-and-zr`) and no face button is held with it, up to 20 game steps (a third of a second at any rate) after it is let go, and
never for a topspin, a slice or a flat, which no trigger makes. With the game's own settings no trigger makes a shot, so
none ever moves. `gamepad-map` is followed back to the controller's own trigger, so a ZL put on A moves nothing and an A
put on L2 moves L2. The first version felt in a match (2026-12-30) drove both triggers for a shot of any button: the
owner wanted them only when he uses them.

**How it gets there.** The two effects are the controller's own (0x21 and 0x26, the bytes RenHDrum writes), sent with
`SDL_SendGamepadEffect` in a report that enables nothing but the triggers, only when they change; SDL's driver writes it by
cable and by Bluetooth. So it needs neither RenHDrum nor HD Haptics+, and each player's controller has its own. While the
option is on RenHDrum's bridge is told that the triggers are the host's (`rh_trigger_external`): HD Haptics+ then
keeps its haptics and the speaker and leaves the triggers alone; with the option off it has them back. The first
version asked RenHDrum for the effects (`rh_trigger_intent`), which its bridge ignores unless HD Haptics+ is on: in
the owner's test nothing moved.

The log says who has the triggers, each time they become free and why; each charge and each shake, with the trigger and
the strength; what each player gave L, R, ZL and ZR in the game; and at the end how many effects were sent and refused
and how many hits were made with other buttons. The owner felt the effects in a match on his DualSense; the rule of
which trigger was changed after that and has not been felt yet.

### Hits on the controller's speaker

`pad-speaker` says what a DualSense's speaker plays while HD Haptics+ is on: `game` (the default), the game's own hit
sounds on the controller of whoever hit the ball; `off`, nothing. The television's sound is the same in both. The clicks
HD Haptics+ makes from the vibration never play: the owner wants the game's sounds or a silent speaker. `pad_speaker.c`, on the gamepads thread, joins two things:

- **a sound of a hit started** (`audio.md#when-a-sound-starts`), with its number and the time;
- **a player hit the ball** (`match_events.c`, a reader of its own, with the guards of [Hit vibration](#hit-vibration)).

A sound that starts from 20 ms before a hit is read to 60 ms after it is that hit's (the nearest, if two could have it)
and goes to that player's controller, whole, from the samples in memory (`audio.md#the-hit-sounds-in-memory`). A Fever
Racket's own sound is taken only with a Fever shot. A sound of nobody's hit (the computer's, a replay's, a menu's) plays
on no controller. With `pad-speaker-hits` at `all`, a player's hit also plays on the other controllers, and one of
nobody's that starts in play on all of them, at half the level.
`pad-speaker1`..`4` turn a player's off. The two windows are a starting point, **not measured in a match**: the log
says how long after its hit each sound came.

**How it gets there.** Every round gives what is due up to 40 ms ahead, in pieces of 5 ms: RenHDrum keeps some 170 ms
of a sound and forgets one not fed for 100 ms. A round that comes more than 80 ms late goes on from there instead of
catching up in a burst. RenHDrum mixes the sound with the vibration, filters what a small speaker cannot play and
applies its **Controller speaker volume** (`dualsense_game_sounds_volume`, on its page). Its bridge sends a sound to
every DualSense, so `tools/build/renhdrum-speaker-pad.patch` adds `rh_game_audio_push_for`, for one controller.
RenHDrum's own two switches are held where this needs them, whatever `renhdrum.ini` says and never shown
([HD rumble's page](#hd-rumbles-page)): `dualsense_speaker_taps` off, `dualsense_game_sounds` on. Read in RenHDrum 0.9.1's
source: with the taps off the sounds it is given, the motors and the triggers go on.

**When it stays silent**: HD Haptics+ or HD rumble off (RenHDrum's speaker needs them; the log says so), another window
in front with `background-mute`, a controller RenHDrum does not play, and a wired DualSense that is Windows' default
output, which plays the whole game already. HD Haptics+ also moves the triggers at every vibration;
[Charging on the triggers](#charging-on-the-triggers) keeps them for the shots made with them.

### HD rumble

Every player's controller whose family has an engine (its row of the controller table) is RenHDrum's, and each plays
its own player's values: the bridge takes the controller a value is for (`rh_vibration_for`, since 0.8.1; before it,
only player 1's controller could be given to it). `pad_hd.c` keeps the routing: npad.c counts every change of the
controllers on No1 to No8 (`npad_player_changes`, an atomic the gamepads thread reads each round, 2 ms). At a change,
the controllers that lost their player or their engine are let go first (`rh_detach`: the neutral packet), then the
others are given to the bridge (`rh_attach`), in the players' order. So the engines follow a controller that joins,
leaves, or changes player because the game swaps, merges or splits them.

A controller plays through RenHDrum or on its motors, never both and never neither. The device's own switch
(`pad_gamepad_set_hd`) moves its values between the two and follows `rh_is_active`, asked when the controller is given,
twice a second, and at the next round when the bridge did not take a value (`rh_vibration_for` answers 0): a wired DualSense's engine starts only when its audio output opens, which the bridge tries
again by itself, and a Bluetooth one can stop. The log says each change (`input: RenHDrum plays player 2's DualSense
(...) (HD rumble)`, `input: RenHDrum lets ... go`). Everything that calls the bridge but the values runs on the
gamepads thread: the bridge calls SDL.

**What still plays on plain motors.** The bridge has one engine for each family but the DualSense's, which has one per
controller (up to 8, by cable and Bluetooth together). Read in the 0.9.1 bridge (`rh_engine`, `rh_pro2` and `rh_xb`
against `rh_ds_slots`):

| Controllers at the same time | HD rumble | Plain rumble |
|---|---|---|
| any number of DualSense and DualSense Edge | all | none |
| two or more Switch Pro Controllers | the lowest-numbered player's | the others |
| two or more Switch 2 Pro Controllers by USB | the lowest-numbered player's | the others |
| two or more Xbox One / Series controllers | the lowest-numbered player's | the others |
| one of each of the above | all | none |
| Joy-Cons, DualShock 4 and 3, Xbox 360, Steam's and generic pads, any virtual gamepad | none | all |

The controllers left out are never offered: the bridge keeps the ones it was given and hands them a freed engine by
itself, which our routing would not know. When the player who holds the engine leaves or swaps, the next one gets it; so it does when
the bridge refuses or stops playing the lower-numbered one, which is offered again when its player or an option changes.
Only the ids the bridge takes count (`pad_map_hd_engine`): another maker's pad that SDL types as a Switch Pro or a PS5
controller rumbles plainly and holds no engine. A
Switch 2 controller by Bluetooth is not RenHDrum's at all: our own link sends it the values as they are
([its page](switch2-bluetooth.md)). RenHDrum's options are one set, shared by all the controllers it plays.

The values reach the bridge on hid's IPC threads with `npad.c`'s lock held. The exit report says what that cost
(`input: RenHDrum took N vibration values, the slowest call X ms, Y over 1 ms`) and what the game asked for (`hid:
vibration values: N of M not neutral, amplitude up to X, frequencies A to B Hz`).

The switches are live (RenHDrum 0.7.2's checklist, item 3, and its "Runtime toggle"). HD rumble plays only while both
`vibration` and `hd-rumble` are on; `pad_hd.c` keeps its own copy of the two (its appliers) and the gamepads thread
acts at its next round (2 ms): off, the controllers are let go first (their motors take the values; with `vibration`
off nothing reaches them) and then the bridge's own master switch goes off (`rh_set_enabled(0)`: every engine released,
its neutral packets); on, the switch first, then the controllers are taken again. `renhdrum.dll` is loaded at the
start whatever the switches say, so turning them on in the menu needs no restart, and the master switch is set before
`rh_load` so that `renhdrum.ini`'s own `enable_hd_rumble` never overrides ours (the bridge keeps a value the host set).
The menu's `hd-rumble` row is shown when RenHDrum's library is up (capability `hd-rumble`).

**Virtual gamepads.** A virtual gamepad standing for a real one (Steam Input's, which SDL reports with a Steam
handle, or one of SDL's own virtual joysticks) is never given to RenHDrum (`pad_map_hd_engine`): the real controller
behind it would vibrate twice, or not at all (RenHDrum 0.7.2's checklist, item 7, and lesson 4 of its section 11); it
rumbles plainly, through Steam. Could one controller appear twice, real and virtual? Not with SDL 3.4.22, read in its
source (`SDL_ShouldIgnoreJoystick`, called by its XInput, DirectInput, raw input, Windows.Gaming.Input and HIDAPI
drivers): Steam's virtual gamepad (28DE:11FF) is dropped unless `SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD` is
set, which Steam sets only for a game it starts, together with `SDL_GAMECONTROLLER_IGNORE_DEVICES` naming the real
controllers, which SDL then drops. Either way one of the two is seen. Not run with Steam open (`docs/tested`).

RenHDrum's bridge asks SDL for its audio at every try to open a DualSense's audio device (each few seconds while a wired one
shows none). SDL counts its callers in 8 bits, so after 256 tries it would start its audio over: `hos_sdl_init` asks once.

### A wired DualSense's volume

By cable RenHDrum plays the DualSense's HD rumble as sound: the controller is a 4-channel audio output, two channels
for its speaker and two for the voice coils. Windows keeps one volume for all four, so an output at 0 % or muted
leaves the controller still while every log line looks right (the owner's PC, 2026-12-29: 0 %, with 15,926 vibration
values sent in the run). By Bluetooth the values travel in reports and no volume touches them.

While RenHDrum plays a wired DualSense, `pad_hd_volume.c` holds that output at 100 % and unmuted
(`plat_haptics_hold`) and puts the player's volume and mute back when the controller is let go or the game ends. The
log says `the DualSense's Windows volume raised from 0% to 100%`. The rest of the rule:

- The output is found by its name ("DualSense", "Wireless Controller") and at least 4 channels. It can appear some
  seconds after the controller: looked for each second, 30 times.
- An output that is Windows' default is left alone. The game's sound plays there, maybe into headphones on the
  controller, and 100 % would be loud. The log says so.
- With several wired DualSenses there is an output for each: looked for until all are found, and all put back when the
  last controller is let go. Which output is whose is not asked, so one that leaves early keeps 100 % until then.
- A volume the player changes during the game is kept.
- With the cable pulled there is nothing to write to and Windows remembers 100 %. The player's value is put back at the
  next release if it is plugged in again during the run. After that, or after a crash, it stays at 100 %.

The need is RenHDrum's finding (`docs/integration/longshot-0.6.0-changes.md`, section 6, 0.8.0); the code is ours.

### HD rumble's page

RenHDrum keeps its own options (how it plays each family: the Switch Pro Controller's Bluetooth mode, the DualSense's
rumble type and strength, the Xbox motors' mode, the advanced timing switches) in a table it publishes
(`renhdrum_options`) and a store it saves to `renhdrum.ini` beside the program. Its guide asks a host to draw its page
from that table and keep no rumble settings of its own (RenHDrum 0.7.2 `docs/integration/ui-guidelines.md`,
`recomp-games.md` section 11, lesson 6). `pad_hd_page.c` offers it to the menu (`ui.md#the-hd-rumble-page`):

- **What is shown**: 26 of 0.9.1's 49 options. Left out: RenHDrum's own on/off (`enable_hd_rumble`: the host's
  switch is `hd-rumble`); the speaker's taps, held off, and their volume; the rows that need the game's state (`RENHDRUM_OPT_NEEDS_GAME_LAYER`) or its sounds
  (`RENHDRUM_OPT_NEEDS_GAME_AUDIO`), but for the speaker's volume
  ([the hits' sounds](#hits-on-the-controllers-speaker)); the old rows kept for old files (`HD_OPT_LEGACY`);
  those of families that have no engine here (the DualShock 4, the Steam trackpads, Flydigi); and
  `xbox_reactive_triggers`, which acts only while the bridge's own effects run (never started here).
- **This game's choices** (`CHOICES` in `pad_hd_page.c`): what differs from RenHDrum's own table. **HD Haptics+**
  (`dualsense_hd_haptics`) is offered but off by default: it makes effects of the L2/R2 triggers out of the
  vibration alone (and opens the speaker for the hits' sounds), and this game sends almost none in play (706 of 72,974 values not
  neutral, all before the match: an older build, 2026-12-10, `notes/plano-18`). On, the triggers would kick in the
  menus and do nearly nothing on court. `trigger_strength` and `trigger_sensitivity` show for the DualSense only and only while
  Haptics+ is on. Our defaults are written when there is no `renhdrum.ini` yet (the first run) and after a reset; a value the player
  chose is never touched at the start, but for the two held ones (`held`): `dualsense_speaker_taps` 0 and
  `dualsense_game_sounds` 1.
- **Reads** (the menu's thread): the option's texts and range, its value (RenHDrum's store, under the bridge's lock),
  the bridge's status line (`rh_status_line`), RenHDrum's version, and the controller it plays (its family's bit in
  the controller table, `hd_rumble`, and its link, by cable or not), the last as the gamepads thread saw it in its
  last round (a device read on the menu's thread could be freed under it).
- **Changes**: a value, the reset to RenHDrum's recommended values and the test vibration are queued and made on the
  gamepads thread at its next round (`pad_hd_page_pump`): an option can make the bridge take or let go a controller,
  which calls SDL. After a change the router asks the bridge at once whether it still plays each controller
  (`pad_hd_recheck`: the DualSense's Standard rumble type takes it off RenHDrum's engines, and its motors then play
  its values). `rh_option_reset` turns the bridge's master switch on: ours is set again after it.
- **The test vibration**: RenHDrum's own pattern (`renhdrum_demo_sample`, `RENHDRUM_DEMO_QUICK_PING`: a 150 ms tap on
  the left, 150 ms of rest, a tap on the right), looked up in the `renhdrum.dll` the bridge loaded, played on player
  1's controller the way the game's values are (`npad_player1_vibrate`: RenHDrum when it plays that controller, its
  motors otherwise; nothing with `vibration` off), then the console's neutral value. It also asks for RenHDrum's trigger
  test (`rh_trigger_test_start`): with Haptics+ on, a trigger held at that moment pulses. That call names no
  controller, so another player's DualSense pulses too if its trigger is held.
- **In use**: of the controllers RenHDrum plays, the lowest-numbered player's.

The options' values live in RenHDrum's `renhdrum.ini`, not in `settings.toml`; a player's file of one RenHDrum
version is read by the next (its keys never change, its guide says).

### Plain rumble

A PC controller's rumble is two motors with a weight on each (ERM): the heavy one turns slowly (the low-frequency
motor), the light one fast. The console's controllers have a linear actuator per side that plays two bands of
amplitude and frequency each, and a Switch 2 game sends those in the small, audio-range amplitudes the actuator needs:
a motor driven linearly by them barely turns. `rumble.c` plays them as mkw-recomp, also a Switch 2 game's
recompilation, does (MIT, ported: `THIRD_PARTY_NOTICES.md`, `docs/research/controls-plano-14.md`):

- **The mixer.** Each band goes to the light motor by its frequency's share, none at 160 Hz and below (the low band's
  neutral frequency), all at 320 Hz and above (the high band's), on a log scale between, and the rest to the heavy
  motor; a motor's two bands of one side add as energy (the root of the summed squares); the stronger side drives
  each motor. So the side the game vibrates does not choose the motor; the pitch does.
- **The curve and the strength.** A motor's value is amplitude^0.6 x the strength of its range, saturating: 0.1
  becomes 0.25 before the strength, and at the default 130 % (`rumble-strength`, live, 0 to 300 %: mkw-recomp's
  default and range) the motor is at full drive from 0.66 up. The strength is plain rumble's only: RenHDrum takes the
  values raw and has its own (`gain`, on its page), so the intensity is applied in one place per controller (RenHDrum
  0.7.2's checklist, item 2). A weak value of 0.05 at 160 Hz drives the
  heavy motor at 14,119 of 65,535, against 3,277 when the stronger band was played as it came (before plano-14).
- **The timing**, in hid's sampling rounds (`npad.c`, every 4 ms): a side not updated for 250 ms is silent; each send
  lasts 250 ms and an unchanged value is sent again every 50 ms while it plays, so the motors stop by themselves when
  the game stops sending (a pause, a freeze, the program gone); a changed value goes at most every 10 ms, a stop at
  once.

While RenHDrum plays a controller its motors stay still; the values are kept, so the motors take over at once when
RenHDrum lets it go.

### Gamepads

The SDL worker publishes each reading with the focus session captured before reading the device.
`GpSamples` keeps the latest axes, motion and battery data plus any button presses and trigger threshold
crossings seen since the last HID sample. Each rising edge survives until one sample. A held control
does not delay its release. Disconnect, loss of focus or a different session clears pending and held
input, even if focus returned between two reads. Connection and power information remain available.
Taps entirely between SDL polls are invisible. Multiple presses of one button within one HID sample
coalesce. [Comparison with Longshot, MKW and TOTK](../../research/window-and-input.md).

`pad_sdl.c` opens SDL3 at run time (`SDL3.dll` beside the program, 3.4.22 built by `tools/build/deps.py`; on Linux
the system's `libSDL3.so.0`, 3.2 or later). Every SDL call is made on a thread of its own, "gamepads": SDL counts the
thread that initialises it as its main thread, and its start took from 0.03 s to 5.03 s on the test PC (measured,
runs of 2026-12-07; when it ran on hid's sampling thread, the npads got no sample for 5 s). That thread reads every
open gamepad every 2 ms into a reading the sampler takes under `pad_sdl.c`'s lock, and plays what the sampler asks
(rumble, the player number) on the gamepad; on Windows SDL finds devices on a thread of its own. SDL's events are off
(nothing pumps them); each round calls `SDL_UpdateGamepads`, a scan every 50 ms opens new gamepads and closes those
that went away (hot-plug), and unread events are dropped every second. Hints set before starting: Joy-Cons upright
(`SDL_JOYSTICK_HIDAPI_VERTICAL_JOY_CONS=1`), a left and a right Joy-Con combined into one pair
(`..._COMBINE_JOY_CONS=1`), Sony's sixaxis driver used for a DualShock 3 where it is installed
(`..._PS3_SIXAXIS_DRIVER=1`), enhanced reports (sensors) for DualShock 4 and DualSense. Gamepads count for the game
only while its window has the keyboard focus (`plat_input_focused`; always in a run without a window): another
program in front sees nothing pressed in the game. The window opens with the focus unless `--window-focus 0`
(`window.md#the-focus`).

With no open gamepad the worker waits until the next 50 ms device scan. That scan reads a newly opened
pad immediately and resumes the 2 ms interval. The keyboard and HID sampler keep their own timing.
The exit path publishes a stop request and tries to wake the idle worker without blocking on its lock.
A missed wake is bounded by the next scan. See the [keyboard and virtual pad runs](../../research/window-and-input.md#controller-checks).

#### Slow SDL calls

Every SDL call of `pad_sdl.c` is timed (`SD`), and so are the calls into RenHDrum, which calls SDL (`TIMED`). One of
3 ms or more, longer than the time between two readings, is a line of the log: `input: slow: SDL_UpdateGamepads took
41.3 ms`, once a second for each name, the next line counting those in between. SDL's start is one line by step:
`input: SDL's start by step:` with the milliseconds of the library, the events, the joysticks, the gamepads, the
mappings file when there is one, RenHDrum and the device list. The three layers are started one after the other to be
timed apart, in the order `SDL_InitSubSystem(SDL_INIT_GAMEPAD)` starts them itself; `joysticks` is where the drivers
look for devices. The lines only tell: no driver was turned off.

Our `SDL3.dll` is SDL's own source built with libusb loaded at run time (plano-14 C2,
`build.md#third-party-libraries`): it has SDL's Switch 2 driver, which the official Windows DLL lacks. SDL opens the
Switch 2 Pro Controller, Joy-Con 2 and the Switch 2 GameCube controller (and the GameCube adapter) through
`libusb-1.0.dll`, beside the program, and every other controller through Windows as before; the DLL is loaded when
SDL's gamepad layer starts (measured: in the process with `WinUSB.dll`), and SDL runs without it (measured: the same
gamepads, the same start). The driver reads them by USB cable only (SDL: "not supported over Bluetooth") and needs
WinUSB bound to the controller's vendor interface; whether Windows binds it by itself is not known
(`../../research/controls-plano-14.md#sdl-3422-with-libusb-c2`). Untested: no Switch 2 controller was on the test PC.

The controller table (`pad_map.c`, `FAMILIES`) has one row per family, matched in order by SDL's gamepad type and,
where the row sets them, its vendor and product ids; the last row takes any gamepad. A row says what the family is to
the console, whether RenHDrum has an engine for it, and its colours. Everything else is the device's own capability
as SDL reports it: motion sensors (an accelerometer and a gyro both), rumble, player lights or a light bar, battery.

| Row | Recognised by | Style to the game | Why |
|---|---|---|---|
| Switch 2 Pro Controller | type Switch Pro, 057E:2069 | FullKey | what it is |
| Joy-Con 2 (L), (R), pair | Joy-Con types, 057E:2067, 2066, 2068 | Joy-Con styles | what they are |
| Switch Pro Controller | type Switch Pro | FullKey | what it is |
| Joy-Con (L), (R), pair | Joy-Con types | Joy-Con styles ([Joy-Cons](#joy-cons)) | what they are |
| DualSense (and Edge) | type PS5 | FullKey | |
| DualShock 4 | type PS4 | FullKey | |
| DualShock 3 | type PS3 | FullKey | |
| Xbox One / Series | type Xbox One | FullKey | |
| Xbox 360 | type Xbox 360 | FullKey | |
| Steam Deck / Steam Controller | type Steam | FullKey | |
| Generic gamepad | anything else (standard, GameCube, unknown) | FullKey | |

A controller that is not Nintendo's is a Pro Controller to the game: the console's whole controller with two sticks,
four face buttons, two shoulders and two triggers per side, + and -, and the first style in the set 0x1f the game
supports (FullKey). Handheld is the console's own screen and controls, which a PC controller is not; a Joy-Con style
would split the controls the game reads.

The controls (`pad_map_gamepad`): the d-pad, shoulders, stick clicks, + (start) and - (back) where the Switch has
them; a trigger past half of its travel is ZL or ZR (the console's are digital); the sticks past their dead zone (`stick-deadzone`: a percentage, or `auto`, 10 %
and, for an Xbox controller, Microsoft's 24 % left and 26.5 % right, since its sticks can rest that far off centre;
a stand-in such as Steam's virtual gamepad keeps 10 %, its program having applied its own),
rescaled to full tilt; HOME (guide), Capture (misc) and a touchpad click are the system's, not the game's; a Joy-Con's
rail buttons are SL and SR (SDL's paddles). The face buttons follow the `face-buttons` option:

- `label` (default): the button printed with the letter the game shows is that button (an Xbox pad's A, at the bottom,
  is the Switch's A); a controller with shapes (PlayStation) goes by position. The game shows letters on screen, so a
  player presses what he reads. SDL gives the labels (`SDL_GetGamepadButtonLabel`).
- `position`: the button where the Switch has it (the right one is A, the bottom one B).

Nintendo's controllers are the same either way.

#### A player's own layout

`gamepad-map` (`pad_buttons.c`) says which of the pad's buttons presses each of the game's sixteen (the PAD_* bits A to
DOWN). A layout is a permutation, 4 bits a button in one 64-bit word, so the sampler reads it with one atomic load and
no button of the game can be left without one: binding a button the pad already uses swaps the two, and a value that
gives one button to two is refused (`[buttons]`). `npad.c` applies it to devices with `own_layout` (a whole controller
or a pair of Joy-Cons; half of the buttons are missing on one Joy-Con) after the menu's hold, so the overlay menu reads
the usual buttons and no layout locks a player out. It changes while the game runs; the icons of the game's font follow
at the next start (`fonts.md#a-players-own-layout`). One layout serves every gamepad: a layout per controller or player
is not done. mkw-recomp has button bindings too; that was the idea, the code is ours.

Unknown joysticks: SDL's mapping database (built in) and the `gamepad-mappings` file (gamecontrollerdb.txt lines,
read at start) name a joystick's controls. A joystick still without a mapping that has at least 4 buttons and 2 axes
gets the fallback mapping (`pad_map_fallback`: the common generic layout of buttons 1 top, 2 right, 3 bottom, 4 left,
then L1, R1, L2, R2, select, start, the stick clicks; the sticks on the first four axes; the d-pad on the first hat);
the log gives the line with its GUID for the player to correct in the file.

A gamepad SDL cannot open is not connected (the console's answer for a controller that is not there); the log says
why once.

### At exit

Every way a game run ends (the game exits, the window is closed, the watchdog, a fatal error, a crash: all through
`kern_exit_process` and the exit report, `app/main.c`) stops the controllers (`input_stop`): hid's sampler is told to
stop, then the gamepads thread ends its round and, on that thread (SDL's gamepads belong to it), stops every motor,
shuts RenHDrum down (`rh_shutdown`: its neutral packets, a DualSense's speaker and triggers released, its threads
ended) and then closes every gamepad (`SDL_CloseGamepad`), in that order (RenHDrum 0.7.2
`docs/integration/recomp-games.md` section 10.2 and section 11, lesson 1). Closing is what takes a wired Switch Pro
Controller out of the full-report mode (0x30) SDL put it in; a controller left in it reads, in Windows, a stick held
up-left and buttons pressed after the game ends, until it is unplugged. The exit waits up to 1.5 s for that (the
bridge joins its threads, closing writes to each controller) and says it in the log (`input: 1 gamepad closed at
exit, 59 ms after the stop was asked`: run R1 of 2026-12-09, a DualSense by USB that RenHDrum played); past 1.5 s
the process ends anyway and the log says so. The work is the gamepads thread's and the exit only waits for it,
bounded: a crashed thread holding a lock RenHDrum needs (the bridge's advice: no `rh_shutdown` from a crash handler)
delays the end by 1.5 s at most, never stops it.

### Controller identity

Each device has an identity (`PadDevice.id`), the value a player option names ([Choosing the
players](#choosing-the-players)) and the first column of `--list-controllers`:

| Device | Identity | Stable |
|---|---|---|
| the keyboard | `keyboard` | always |
| a pad script | `script1`, `script2`... in the order of the `pad-script` option | as long as the option is the same |
| a gamepad with a serial number | `vvvv:pppp:s=<serial>` (vendor and product ids in hex; characters other than letters, digits, `-`, `_`, `.` become `_`) | across unplugging, restarts, USB ports, USB and Bluetooth; two controllers of one model are told apart |
| a gamepad without one, with a device path that names the device instance (Windows: a path starting `\\?\`) | `vvvv:pppp:p=<8 hex digits>`, the FNV-1a hash of the path | across unplugging and restarts while it stays on the same USB port (the instance id of a USB device without a serial number comes from its hub and port); a Bluetooth device's comes from its address |
| any other gamepad | `vvvv:pppp:n=<rank>`, 1 for the first of its model connected, 2 for the second... (the lowest rank no connected controller of that model holds) | only by order: one controller of a model is always `n=1`; two identical ones are told apart by the order they connect, and swap identities if they connect the other way round |

What SDL 3.4.22 reports (read in its source, not measured on devices): its HIDAPI drivers give the controller's own
serial, the Bluetooth address for the DualShock 4, the DualSense (and Edge), the Switch Pro Controller, the Joy-Cons
and the Switch 2 controllers; a USB device's serial-number string where it has one. On Windows an Xbox controller
reads through XInput, whose path is `XInput#<slot>` (the slot Windows gave it): no serial, no stable path, so `n=`.
DirectInput gamepads (generic ones) have their HID path. On Linux SDL's paths are `/dev/input/eventN` or
`/dev/hidrawN`, numbered as devices come: a gamepad without a serial is `n=` there. A Joy-Con pair SDL combines into
one controller is identified as SDL reports the combined device. The identity is taken when the gamepad is opened.
The same identity twice (one controller reported twice) gets `.2`, `.3`...

### Choosing the players

Options `player1`..`player4` (players 1 to 4 are npads No1 to No4): `auto` (default: the console's order of
connection), `none` (no controller is given that npad), `keyboard`, or an identity. `npad.c` keeps the choices:

- A chosen device takes its npad whenever it connects and the npad is free; the automatic controllers leave that npad
  to it while it is connected and after it has connected once in the run, so a chosen controller unplugged and
  plugged back (or turned off and on) returns to its player. If the game supports fewer npads than its player, it
  waits, as players past the supported ids do.
- Until the devices present at the start are found (the gamepads found within 1 s of SDL being up; at once when there
  are no gamepads), every chosen npad is kept. Then a chosen device not connected is said in the log (`player 2's
  controller ... is not connected: player 2 is automatic until it connects`) and its npad is automatic; the automatic
  controllers seated meanwhile take the lowest free npads again. If it connects later and its npad is taken, it takes
  the next free one (said in the log), and its npad is kept for it from then on.
- `none` keeps the npad empty; `player1=none` also stops the keyboard feeding player 1 (said in the log).
- `keyboard` makes the keyboard that player's controller (the `keyboard` option is then not used).
- Checked before anything starts (`input_check_options`, `runtime/app/main.c`): a value that is none of these warns
  and is `auto`; two players naming one controller is refused (exit code 2, the message names the two options and says
  to give one of them another controller, `auto` or `none`).

### Session order

The menu reads one copy of the first four seats under the npad lock. Each seat reports its display name,
eligibility and activity before the menu consumes the sample. A change in the displayed assignments advances
a generation. `input_move` checks that generation and both seats under the same lock as sampling and removal.
It stops both vibration channels on the affected pads, moves the device assignments, refreshes the style
events, player 1 look, motion state and lights, and keeps known identities in the session's choice table.
Nothing writes the settings store. The normal device arrival path honours these choices on reconnect.
Indistinguishable devices without a stable identity still depend on discovery order.

The source must be an assigned whole device. An empty destination must be automatic. Disabled players,
reserved seats with absent owners, a shared keyboard, split or merged halves, unsupported player IDs and
an active pairing applet are ineligible. The guest swap service retains its own semantics.
Run `input-session-order` for four devices with the same name, distinct identities, stale selections, rumble,
lights, one vacancy, replacement attempts, reconnection and the shared memory samples.

### For a launcher

A launcher lists the controllers, lets the player pick one per player, and starts the game with the choices:

1. `mtf-recomp --list-controllers` (no game files needed) waits 1 s for the gamepads to be found and 0.25 s for their
   battery readings (1.32 to 1.33 s in all, four runs on the test PC with no gamepad connected; SDL's own start is
   part of it and has taken up to 5 s in game runs), then prints on standard output (lines end in CR LF on Windows):

   ```
   # mtf-recomp controllers 1: identity	family	name	gyro	vibration	battery	connection
   keyboard	Keyboard	Keyboard	no	none	unknown	wired
   054c:0ce6:s=a0-ab-51-01-02-03	DualSense	DualSense Wireless Controller	yes	hd	80	wireless
   ```

   One line per controller, tab-separated: identity, family (the controller table's row), the library's name, gyro
   (`yes`, `no`), vibration (`hd`, `rumble`, `none`; `hd` is what RenHDrum can drive, whatever the switches say; in a
   run, with the limits of [HD rumble](#hd-rumble)), battery (percent or `unknown`), connection (`wired`, `wireless`, `unknown`). Lines
   starting `#` are comments (the format line, `# no gamepads: <why>`). The keyboard is always listed. Messages go to
   standard error and the log.
2. The launcher stores the choices in the options (`--player2 <identity>` or `MTF_PLAYER2`), `auto` for players left
   to the console's order.
3. While the game runs, controllers connect and leave as on the console; a chosen one comes back to its player.

The launcher can check a configuration with the same rule before starting: two players with one identity is refused.

### For button icons

The buttons the game draws on screen can follow the controller in the player's hands. Input does not draw them and
knows nothing of fonts or glyphs; it tells, read-only (`input.h`), which controller player 1 holds and how its face
buttons map, and the side that draws reads it (services read input, never the other way).

| Call | What it gives |
|---|---|
| `input_player1_look(InputLook *)`, any thread | `family`: the controller table's row of the device in player 1's hands (npad No1's controller, or the keyboard feeding it once it was used last), exactly as the table names it (`pad_map.c` `FAMILIES`: `Switch 2 Pro Controller`, `Joy-Con 2 (L)`, `Joy-Con 2 (R)`, `Joy-Con 2 pair`, `Switch Pro Controller`, `Joy-Con (L)`, `Joy-Con (R)`, `Joy-Con pair`, `DualSense`, `DualShock 4`, `DualShock 3`, `Xbox One / Series`, `Xbox 360`, `Steam Deck / Steam Controller`, `Generic gamepad`; `Keyboard` for the keyboard; a pad script is `Switch Pro Controller`, the virtual Pro Controller it is); `NULL` when player 1 has no controller. `half`: 0 the whole controller, 1 or 2 the left or right Joy-Con of a pair the game split. `sideways`: one Joy-Con held sideways (No1 shows JoyLeft or JoyRight). `face`: the `face-buttons` option (`INPUT_FACE_LABEL`, `INPUT_FACE_POSITION`). `generation`: counted up at each change of the others |
| `input_look_observe(fn, ctx)` | `fn(ctx)` after each change (a controller connecting or leaving, the hands going from the gamepad to the keyboard or back, the players reassigned, a pair split or merged), at the end of hid's next sampling round (within 4 ms), on the sampling thread, outside input's locks; it reads the look again and must not block. One call per round however many changes it saw; up to 4 observers |
| `input_idle_ns()` | How long every controller has been left alone: the sampling rounds' time since a round found a button held or a stick tilted past a quarter on any connected controller (the keyboard's included), read before the menu's hold; `UINT64_MAX` before any was used. Any thread. The desktop's pointer rule reads it (`window.md#the-pointer`) |

What the icon for each of the game's buttons is follows from the three: the game names its buttons as the Switch's
(A, B, X, Y, L, R, ZL, ZR, +, -, the sticks and the d-pad), and the player presses the button the mapping gives
([Face buttons](../../user/controllers.md#face-buttons)): with `label`, the button printed with that letter (an
Xbox pad's A, at the bottom; PlayStation pads, with shapes, by position); with `position`, the button where the Switch
has it (the game's A is an Xbox pad's B, on the right). Nintendo controllers are the same either way. The keyboard's
keys are its map (`keyboard-map`), not the face option.

A keyboard feeding a gamepad on No1 takes the look at a new press of one of its keys, and the gamepad takes it back at a
new press or tilt of its own (`npad.c`, `feeds_no1`). A button that stays held is no new press, so two devices held at
once do not trade places. A controller that comes to No1 has the look from the start. Only the look follows the hands:
No1's controller, its rumble, motion and player lights do not change.

### The keyboard

`runtime/platform/plat_keys.c` keeps two bits per key. The UI reads the held bit. The keyboard controller
consumes the press bit once per sample and maps every binding from the same snapshot. A tap released
between samples still produces one sample. Auto-repeat produces no new press. X11 requests detectable
repeat for this client and filters adjacent release/press pairs with matching key and time on older servers.
Losing focus clears both bits and starts a new input session. The observer handles F1, F10 and F11 on the
event thread and must return without waiting for the presenter.

The game window's own key messages (`plat_key_down`; no hook, no raw input; every key let go when the window loses
the focus) as a Pro Controller (`pad_keyboard.c`), keys from one table (`pad_map.c` `KEYBOARD_DEFAULT`) changed by the
`keyboard-map` option. Defaults: left stick W A S D; right stick T F G H; d-pad the arrows; A = L or ENTER, B = K or
BACKSPACE, X = I, Y = J; L = Q, ZL = E, R = O, ZR = U; + = ESCAPE, - = TAB; stick clicks C and M. The keys sit where a
Switch controller has its buttons: the left hand on the stick with the shoulders above it, the right hand on the
face buttons in the Switch's diamond, ENTER and BACKSPACE as A and B for menus. Opposite directions cancel; a diagonal
is held on the stick's circle. No sensor (six-axis unconnected), no actuator.

### Pad scripts

`--pad-script <file>[;<file>...]` drives one Pro Controller per file, players 1, 2... in order
(`runtime/input/pad_script.c`). One step per line: `<seconds> <what>`, where `what` is `-` (nothing held), `OFF` (the
controller disconnected) or names joined by `+`: `A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LS RS`,
`LX=<v> LY=<v> RX=<v> RY=<v>` (sticks, -1..1) and `AX AY AZ` (G), `GX GY GZ` (revolutions/s) for the sensor, and
`KEY=<name>` (up to 4 a step): a key of the window's keyboard held as if typed (`F1`, `F11`, `ESCAPE`, `ENTER`, `Q`,
... as `pad_map.c` names them), through the platform's key state and its key observer, so the settings menu's F1 and
F11 and the keyboard controller see it. A step holds until the next (its keys are let go when the next step starts);
`#` starts a comment. Times must be nondecreasing, finite and fit in unsigned 64-bit nanoseconds. Empty values,
empty items between separators and extra fields are errors. A bad line stops the run with its number. Without a script no scripted
controller is connected.

A script drives the settings menu like a player: `PLUS+MINUS` opens it, the d-pad moves, `A` selects or changes, `B`
goes back or closes, `L` and `R` change tabs, `X` puts a row back to its default, `Y` restores the tab (`ui.md#input`).
The routes `docs/dev/game/routes/menu-*-vk.txt` open it in a match and on the title screen, change rows and close it;
each change is in the log (`cfg: <setting> = <value> (menu)`), with the module's counters (`docs/tested/settings.md`).

```
# tap A at 2 s, then hold the left stick half up from 3 s
2.0 A
2.1 -
3 LY=0.5
```

Two scripts take the game from the start to the main menu (`docs/dev/game/routes/main-menu-new-save.txt`,
`main-menu.txt`); what each step does on screen is `docs/dev/game/boot.md#routes`.

### The menu's hold

While the settings menu is open (`ui.md`) the game gets no controller input. `input_filter_set` installs one filter,
called on hid's sampling thread for each device's sample before it reaches an npad: the menu's (`ui_main.c`) reads
the sample (its buttons and left stick: the menu's controls) and keeps it from the game while the menu is open, and
until the buttons and navigation stick held at close are released (so the B that closed the menu does not reach the game). The
npad keeps its last state meanwhile; the end of the run counts the samples held ("samples held by the menu"). The
same filter sees Plus and Minus pressed together, which opens the menu.

The callback and its context change together under the npad lock. Device removal also runs the
callback under that lock with a neutral disconnected sample. This clears the menu even if a scan
removes the device between two sampling rounds. A split Joy-Con pair is sampled once, at the
lower device slot. Splitting or merging clears the old slot if it stops supplying samples.

### The hid service

`runtime/sdk/services/hid.c`, one table row per command. `IHidServer`: 0 CreateAppletResource; 1, 11, 21, 31
Activate{DebugPad,TouchScreen,Mouse,Keyboard} (nothing to update: their lifos stay as the format left them, what a
docked console with none of them shows; the touch screen is off when docked); 66, 67, 79 Start/StopSixAxisSensor,
SetGyroscopeZeroDriftMode (handle checked: style index 3..7, a valid npad, device 0..2); 100, 101
Set/GetSupportedNpadStyleSet; 102 SetSupportedNpadIdType (the ids as an X buffer); 103, 109
ActivateNpad(WithRevision); 106 AcquireNpadStyleSetUpdateEventHandle; 107 DisconnectNpad; 120, 121
Set/GetNpadJoyHoldType; 122, 123, 124, 133 Joy-Con assignment modes (`{u32 npad id, pad, u64 aruid, i64 Joy-Con
0 left / 1 right}`, the id checked as `VerifyValidNpadId` does; the SDK's `SetNpadJoyAssignmentModeSingle(u32 *out,
...)` calls vtable +0x248, command 133); 125 MergeSingleJoyAsDualJoy; 128, 129 Set/GetNpadHandheldActivationMode;
130 SwapNpadAssignment; 200 GetVibrationDeviceInfo; 201, 206, 214 vibration values (214: the Switch 2 form, sent by
`FlushEnqueuedVibrationValues`); 203 CreateActiveVibrationDeviceList (its command 0 ActivateVibrationDevice); 211
IsVibrationDeviceMounted; 1004 SetTouchScreenResolution. The session reports a pointer buffer of 0x1000 bytes: the
SDK refuses to send command 102's X buffer without one. Each command's coverage row: `docs/coverage.tsv`.

## What the console does

The system's hid process samples the controllers and writes the shared memory; the SDK only reads it. Controllers
connect and disconnect; Joy-Cons pair, split and merge as the application's assignment modes say; the controller
applet decides which players stay; the system lights each controller's player number.

## What we do the same and where we differ

- Same: the shared memory's format and the lifo protocol, written so the SDK's own reader accepts it; the command
  table's checks; npad assignment, hot-plug, DisconnectNpad, swap, merge and the Joy-Con modes; the style-set events;
  six-axis units; vibration device answers.
- Different: the controllers are PC devices made Switch controllers by the controller table; sampled at an assumed
  period; a sensorless device's six-axis answer is inferred; plain rumble stands in for HD rumble where RenHDrum has no
  engine free for a controller; gamepads count only while the window has the focus.

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `pad-script` | `MTF_PAD_SCRIPT` | (none) | `;`-separated scripts, one Pro Controller each, players 1, 2... |
| `input-on-read` | `MTF_INPUT_ON_READ` | `0` | the game's read of a controller makes a new sample, waiting up to 1 ms for the gamepads ([A sample when the game reads](#a-sample-when-the-game-reads)); read as the run starts |
| `keyboard` | `MTF_KEYBOARD` | `player1` | the keyboard: feeds player 1, `own` (a player of its own) or `off` |
| `keyboard-map` | `MTF_KEYBOARD_MAP` | `default` | the keys: `button=key[/key]` changes joined by `,` |
| `hid-batch` | `MTF_HID_BATCH` | `1` | a sampling round is written into the game's read-only shared memory as one run: the pages' protection changes once a round (0: twice per write, as before; `kernel.md#shared-memory`) |
| `gamepads` | `MTF_GAMEPADS` | `1` | the computer's gamepads through SDL3 (0: none) |
| `gamepad-map` | `MTF_GAMEPAD_MAP` | `default` | a gamepad's buttons traded among themselves ([A player's own layout](#a-players-own-layout)) |
| `face-buttons` | `MTF_FACE_BUTTONS` | `label` | a gamepad's A, B, X, Y by `label` or by `position` |
| `gamepad-mappings` | `MTF_GAMEPAD_MAPPINGS` | (none) | a file of SDL mappings adding to or correcting SDL's own |
| `dsu-motion` | `MTF_DSU_MOTION` | `0` | motion from a DSU server for a controller without a gyro; live ([Motion from a DSU server](#motion-from-a-dsu-server)) |
| `dsu-server` | `MTF_DSU_SERVER` | `127.0.0.1:26760` | that server: a numeric IPv4 address of this PC or its network, or `localhost`, with a port or not |
| `switch2-bluetooth` | `MTF_SWITCH2_BLUETOOTH` | `0` | the Pro Controller 2 and Joy-Con 2 over Bluetooth, without SDL; live ([Switch 2 controllers over Bluetooth](switch2-bluetooth.md)) |
| `vibration` | `MTF_VIBRATION` | `1` | controllers vibrate when the game asks (0: never) |
| `hd-rumble` | `MTF_HD_RUMBLE` | `1` | HD rumble through RenHDrum on every player's controller that takes it (0: plain rumble everywhere); live ([HD rumble](#hd-rumble)) |
| `rumble-strength` | `MTF_RUMBLE_STRENGTH` | `130` | plain rumble's strength in percent, 0 to 300 in steps of 10 in the menu (0: the motors stay still); live; RenHDrum's controllers are not scaled by it ([Plain rumble](#plain-rumble)) |
| `hit-vibration` | `MTF_HIT_VIBRATION` | `1` | the controllers vibrate at their players' hits (0: only the game's own vibration); live ([Hit vibration](#hit-vibration)) |
| `hit-vibration1`..`4` | `MTF_HIT_VIBRATION1`..`4` | `1` | a pulse on that player's controller when the player hits the ball; live ([Hit vibration](#hit-vibration)) |
| `hit-vibration-strength1`..`4` | `MTF_HIT_VIBRATION_STRENGTH1`..`4` | `100` | its strength in percent, 0 to 200; live |
| `hit-vibration-charge` | `MTF_HIT_VIBRATION_CHARGE` | `1` | a light touch when a charge is full; live |
| `pad-speaker` | `MTF_PAD_SPEAKER` | `game` | a DualSense's speaker with HD Haptics+: `off` or `game`; live ([Hits on the controller's speaker](#hits-on-the-controllers-speaker)) |
| `pad-speaker-hits` | `MTF_PAD_SPEAKER_HITS` | `mine` | whose hits each controller plays: `mine` or `all`; live |
| `pad-speaker1`..`4` | `MTF_PAD_SPEAKER1`..`4` | `1` | that player's controller plays the hit sounds; live |
| `hit-triggers` | `MTF_HIT_TRIGGERS` | `0` | a DualSense's L2 or R2 gets harder while its player charges a shot with it and shakes at that hit; live ([Charging on the triggers](#charging-on-the-triggers)) |
| `player1`..`player4` | `MTF_PLAYER1`..`MTF_PLAYER4` | `auto` | the player's controller: `auto`, `none`, `keyboard` or an identity ([Choosing the players](#choosing-the-players)) |

`--list-controllers` (a mode, not an option) prints the controllers connected and exits ([For a
launcher](#for-a-launcher)).

## How to test it

`npad_test_reset` reformats the existing HID shared memory in both the input and kernel copies.
This keeps sample counts independent of test order. The game never calls this helper.

- `input-short-presses` checks quick taps, repeat, shared bindings, trigger edges, current sticks and motion,
  disconnect and losing and regaining focus between polls. The pad readings are synthetic.
- `input-filter-disconnect` checks removal between samples, a device reporting disconnect, slot reuse,
  callback replacement and a Joy-Con split and merge that change the sampled slot.

Self-tests (`runtime/tests/test_input.c`), no device needed:

- `input-stand-in`: a gamepad with motion as a right Joy-Con where only one Joy-Con is supported, one without left out,
  the whole controller back afterwards.
- `input-dsu-packets`, `input-dsu-client` (`runtime/tests/test_dsu.c`): the protocol's packets, damaged ones dropped, the
  server's address; a made-up server on this PC read by the client, its silence, the setting turned off.
- `input-hit-speaker` (`runtime/tests/test_hits.c`): made-up sounds and hits: each sound whole on its own player's
  controller, never more than 40 ms ahead; nobody's sound on none; the Fever sounds, the modes and the players' switches.
- `input-match-events`, `input-hit-vibration`, `input-hit-triggers` (`runtime/tests/test_hits.c`): the events of a match
  built in memory (a rally, the replay, new points, damaged values, the queues, the online guard); the pulses on
  synthetic controllers, each harder kind of hit stronger as a DualSense plays it, mixed with the game's values, each
  player's on that player's own; the bytes sent to two DualSenses' triggers, none for a face button's shot, only L2's
  for a shot by L2.
- `input-pad-script`: a script's steps at their times, a stick value, motion, OFF, the device's kind and sensor.
- `input-layout`: the player's own layout (swaps, its text, refusals), and a gamepad through npad while the menu holds it.
- `input-maps`: the keyboard's defaults and the option's changes, opposite keys, the platform's key state; a gamepad's
  face buttons by label and by position for Xbox, Nintendo and PlayStation descriptions, a Joy-Con's rails, the dead
  zone; SDL's sensor axes into the console's; battery levels; the fallback mapping.
- `input-hid-shmem`: the shared memory mapped as the SDK maps it; the format's capacities; no controller before
  ActivateNpad; then FullKey on No1, its event, colours, device type, battery and system properties; the newest entry
  read with the SDK's protocol, with the stick's direction bit; consecutive sampling numbers.
- `input-players`: 4 players in order, a fifth waiting, one leaving and the waiting one taking its npad,
  DisconnectNpad until a new press, SwapNpadAssignment, the applet's limit of one and its lifting with what the applet
  reads (`npad_players_now`: count among No1..No<max>, the npads present, everyone's buttons), fewer npad ids, the
  keyboard as player 1 and as a feeder, the stick held on its circle. The controller applet itself:
  `services.md#how-to-test-it` (`applet-controller`).
- `input-six-axis`: units, axes, the 5 ms spacing, a turn integrated into angle and direction, a round without a
  reading, stopping; a device without the sensor (IsConnected clear, numbered, zeros).
- `input-joycons`: a pair as JoyDual (device type, colours, properties, attributes with cables, per-side batteries,
  two sensors, player light), split by the Single mode (left stays, right to No2, each side's controls, properties),
  vibration on the right side through No2's JoyRight handle, merge back; a lone left Joy-Con (JoyDual half, JoyLeft,
  Dual again); two single Joy-Cons merged, two of one side refused (2202-0602), split again keeping the right.
- `input-families`: one synthetic device per row of the controller table (vendor and product ids and capabilities
  written in the test, as SDL would report them: Xbox 360, Xbox Series, DualShock 3, DualShock 4, DualSense, DualSense
  Edge, Switch Pro, Switch 2 Pro, Joy-Con L, R and pair, Joy-Con 2 L, R and pair, Steam Deck, a generic pad, a
  GameCube controller, an unknown one): its row, kind, sensors, vibration kind, lights; on the npad: style, device type,
  the button that is A, ZR from an analog trigger, the stick's direction bit, battery, player light, the six-axis
  answer with and without the sensor, vibration on its motors. Then face buttons by position, a controller that goes
  away, HD rumble routed to its source while RenHDrum drives it and not doubled as plain rumble, its motors taking
  over when RenHDrum lets it go, four players of four families; RenHDrum's family bits, none for a stand-in or another
  maker's pad of the same SDL type.
- `input-rumble`: plain rumble (`#plain-rumble`): the light motor's share of a band by its frequency; a motor's value
  (zero, saturation, the linear case, the curve lifting weak values, the strength); the mixer (each band to its motor,
  two bands as energy, the stronger side, a silent side); the timing in sampling time (sent at once, refreshed after
  50 ms, a change held to 10 ms, a stop at once, a side stale after 250 ms, quiet while RenHDrum plays, a value that is
  not a number); a DualShock 4's motors through the npad.
- `input-hd-routing`: HD rumble's routing (`#hd-rumble`) with a fake bridge (no DLL) and five players: two DualSenses,
  two Switch Pro Controllers, an Xbox 360 pad. Each value reaches its own player's controller alone, on RenHDrum or on
  the motors, never both; the second Pro is not offered; nothing redone in a round without a change; the Pros swapped
  (the engine moves), the DualSenses swapped (none moves); a player leaving (the other Pro takes the engine) and
  joining again; a DualSense whose engine stops and starts by itself; a value the bridge did not take (asked at the next
  round); an option's recheck; a bridge that refuses; a Pro refused or stopped leaving the engine to the other; the
  switches through the settings (`hd-rumble` off and on; `vibration` off: the neutral value to every one, the motors
  stopped, nothing let through); the bridge stopping.
- `input-hd-volume`: when the output is looked for, held, found gone and let go, over a fake system; a second
  controller's output, one of the two leaving.
- `input-hd-page`: HD rumble's page over a fake RenHDrum table (no DLL): the rows left out, this game's choices
  (Haptics+ off on the first run and after a reset, the trigger rows' families and requirement), a requirement as a
  shown index, the version and status; a change made only at the gamepads thread's round and clamped by the core, the
  reset; the controller in use (a DualSense by cable) seen after the round; the test vibration's taps on player 1's
  controller, its neutral end and the triggers' pulse.
- `input-choices`: identities (serial, a Windows path, its port changed, XInput's and Linux's paths ranked), the
  values a player option takes and refuses; the options parsed (a typo automatic, one controller named twice refused,
  `none` twice allowed); then with synthetic devices: the automatic order; player 1 chosen (an automatic controller
  connecting first leaves No1 to it), unplugged (another connecting meanwhile does not take No1), plugged back and
  turned off and on (No1 again); a chosen device missing at the start (its npad kept until the start's devices are
  found, then automatic, the automatic controllers moving down), connecting later (the next free npad, its own kept
  from then on, replugged into it); `none` with the keyboard chosen for player 3; `player1=none` with the keyboard
  feeding player 1.
- `input-look`: the scripted controller's family is a row of the table and the keyboard's is not a gamepad row; the
  face option as read; then player 1's look and its observer: no controller, the keyboard alone, a DualSense
  connecting (one call; none in a round without a change), a key and the DualSense in turn, leaving (the keyboard again), a Joy-Con pair, split by the
  game (its left Joy-Con, sideways) and merged, everything gone (one call for two changes in one round).
- `input-on-read`: rounds made for reads: the state as of the read, a read just after sharing it, consecutive numbers,
  two players' taps between two reads each there for its own player and once, an applet's hold, the motion samples' rate.
- `input-ask`: the wait for the gamepads thread: answered, a young reading, no answer (the bound, then no wait until an
  answer); which slow calls are said.
- `input-hid-service`: every `IHidServer` command through `st_call`, the assignment modes with their device type
  (refused without one), 133's answer, then DisconnectNpad; `friend:u` 0 (`services.md#friendu`).

Game runs: the log names every joystick SDL sees (`input: SDL sees ...`), each controller that connects with its row,
style, sensors, vibration and lights (`input: ...`), every npad change (`hid: npad No1: ... (FullKey)`) and, at exit,
the samples and vibration values per device. What ran on which device: `docs/tested/README.md#controllers-phase-9`.

Measured in the game (2026-12-07, `avx2`, `--gpu vulkan`, windowed; routes in `docs/dev/game/boot.md#routes`):

| Run | Input | What happened |
|---|---|---|
| K1 | the keyboard alone (no gamepad, no script): keys posted to the game's window as its own `WM_KEYDOWN` / `WM_KEYUP` messages, not typed | `hid: npad No1: Keyboard (FullKey)`; ENTER took the title screen and closed the five first-visit cards; the arrows moved the main menu's highlight, D (the left stick) too; L (A) opened Modo realista's question, K (B) closed it |
| M1 | one pad script | the main menu, Jogo livre, its rules screen ("Regras da partida"); the A that confirms the rules stops the run (below) |
| D1 | four pad scripts | npads No1 to No4 FullKey (the game sets the ids Handheld, No1 to No4 and the styles 0x1f); R chose "De duplas"; the A that confirms the rules stops the run the same way |

## Known problems

- [Hit vibration](#hit-vibration): the strengths of 2026-12-30 have not been felt in a match yet; the delay from the hit
  to the hand, the pulse of a Fever shot (the ball's `+0x100` was only read in the code), a cancelled charge, doubles, two
  people and match rates above 60 are open. Only the first ball of the list is watched, so a mode with several balls
  misses the others' hits. The rule of which trigger moves
  ([Charging on the triggers](#charging-on-the-triggers)) has not been felt in a match.
- [Hits on the controller's speaker](#hits-on-the-controllers-speaker) have not been heard on a controller: whether each
  sound falls in its hit's window, the delay by cable and by Bluetooth and the level are open. Headphones in the
  controller take the sound by cable; SDL does not tell of them. The sound of a full charge and the bounces are left
  out: which numbers they are, and on whose side a ball bounces, was not measured.

- Assumption: the sampling period of 4 ms (not measured on a Switch 2); six-axis samples 5 ms apart (nxnative's,
  not measured here).
- Assumption: a controller without the sensor answers six-axis samples with IsConnected clear and zeros.
- `input-on-read` has not run in the game: neither its effect on the latency nor its cost is measured.
- Assumption: the stick-direction bits at half of a stick's travel (the console's threshold was not read).
- Assumption: which of 2202-0601 and 2202-0602 MergeSingleJoyAsDualJoy answers in each case; JoyDual's dual battery,
  charging and powered fields.
- Assumption: the colours (the library reports none; the console reports the controller's own).
- Assumption: the pointer buffer size 0x1000 (the console's was not read; it holds every request this SDK sends).
- Two Switch Pro Controllers, two Switch 2 Pro Controllers by USB or two Xbox controllers: only one of the two has HD
  rumble (the bridge has one engine for each; the table in [HD rumble](#hd-rumble)). Several controllers at once were
  tested with a fake bridge only: a single DualSense was at hand.
- An exit that skips the normal end (exit codes 70 and 78, the watchdog's 3, the launcher's forced end) does not pass
  through `rh_shutdown`: a DualSense by Bluetooth may keep its last trigger effect until it is turned off.
- The Xbox trigger motors (`xbox_trigger_rumble`) were not tried on a real controller.
- Switch 2 controllers: SDL reads them over USB only, through libusb ([Gamepads](#gamepads)); on Windows only when WinUSB is the
  driver of the controller's vendor interface, which Windows may or may not bind by itself (not known). Not tried on
  a real controller. Over Bluetooth the runtime reads them itself ([its page](switch2-bluetooth.md)), also not tried.
- Assumption: the gamepads present at the start are those SDL finds within 1 s of starting (a player option naming one
  found later treats it as connecting later); not measured with real controllers.
- An identity without a serial number or a Windows device path (`n=`) tells identical controllers apart only by the
  order they connect ([Controller identity](#controller-identity)).
- One early crash in guest code (worker threads at `sdk+0x149c70` reading address -1, 0.22 s into the boot) in 1 of 20
  runs of 2026-12-07 with this build, 0 of 16 repeats (8 with gamepads off, 8 on); three crashes at the same return
  address are in the main tree's logs of 2026-12-06. Not caused by input as far as measured; reported, not fixed here.
- Confirming Free Play's rules (singles or doubles) makes the game call `nn::nfp::Initialize` (amiibo), which opens
  the service `nfp:user` (caller `nro0+0x91be50`); runs M1 and D1 stopped there (exit 79) until phase 10 answered it as
  a console with no amiibo (`services.md#nfpuser`).

## Code files

`runtime/input/pad.h`, `npad.c/.h`, `match_events.c/.h`, `hit_vibration.c/.h`, `hit_triggers.c/.h`, `pad_speaker.c/.h`, `vibration_note.c/.h`, `hid_shmem.c/.h`, `motion.c/.h`, `pad_map.c/.h`, `pad_gamepad.c/.h`, `rumble.c/.h`,
`pad_hd.c/.h`, `pad_hd_volume.c/.h`, `pad_hd_page.c/.h`, `pad_sdl.c`, `pad_keyboard.c`, `pad_script.c`, `pad_dsu.c/.h`, `input.c/.h`
(`runtime/input/README.md`); `runtime/sdk/services/hid.c`; `runtime/platform/platform.h` (keys, focus);
`runtime/tests/test_input.c`, `test_hits.c`, `test_dsu.c`; the HD rumble page's drawing: `runtime/ui/ui_hd.c`.
