# runtime/input

(Phases 5a and 9.) The game's controllers below the `hid` service (`runtime/sdk/services/hid.c`): the players on the
npads, the shared memory in the format this SDK's own code sets up, its sampling, the six-axis sensors, vibration, and
the devices behind them. Reference: `docs/dev/reference/input.md`; for players: `docs/user/controllers.md`.

Layer: beside `sdk` (`ARCHITECTURE.md` section 3); `hid.c` includes `npad.h` and `hid_shmem.h`, the composition root
`input.h` and `npad.h`. Nothing here knows a window system: the keyboard comes through the platform layer
(`plat_keys_sample`).

| File | Contents |
|---|---|
| `pad.h` | `PadDevice`: one controller as hid sees it (style, device type, colours, its state with motion, its vibration), the Controller seam of `ARCHITECTURE.md` section 4 |
| `npad.c/.h` | The npads and the players on them: assignment as the console does it (lowest free supported npad), the player options' choices (a chosen device's npad kept for it), hot-plug, DisconnectNpad, swap, merge and the Joy-Con modes, a motion gamepad standing in for a Joy-Con, the controller applet's player limit, the keyboard feeding player 1, six-axis sensors started per handle, vibration routed to the device (its own copy of the `vibration` setting, kept by an applier), the 4 ms sampling thread |
| `hid_shmem.c/.h` | The 0x40000-byte shared memory: the console's format, an npad's fixed fields, its seven style lifos and six six-axis lifos, written as the SDK's readers expect |
| `motion.c/.h` | The six-axis fusion: angle and direction from accelerometer and gyro (ported from mkw-recomp, `THIRD_PARTY_NOTICES.md`) |
| `pad_buttons.c/.h` | The player's own layout of a gamepad's buttons (`gamepad-map`): swaps, their text, applied by `npad.c` |
| `pad_map.c/.h` | The one mapping table: the keyboard's default keys and the keyboard-map option, the controller table (a row per gamepad family), a gamepad's buttons by position or label, the dead zone and trigger threshold, SDL's sensor axes to the console's, battery levels, the fallback mapping, a controller's identity and the values a player option takes, RenHDrum's families among the rows (`pad_map_hd_families`) |
| `pad_hd.c/.h` | HD rumble's routing: every player's controller RenHDrum has an engine for, followed as the players change, the others on their motors; the bridge behind `HdBridge` (RenHDrum's in `pad_sdl.c`, a fake in the self-tests) |
| `pad_hd_page.c/.h` | HD rumble's settings page as input offers it to the menu: RenHDrum's own options (shown, read, changed on the gamepads thread) with this game's choices over them (rows left out, defaults), its status line, the controller it plays, the test vibration; the options behind `HdOptionsSource` (RenHDrum's in `pad_sdl.c`, a fake in the self-tests) |
| `pad_hd_volume.c/.h` | When the Windows volume of a wired DualSense, which scales its HD rumble, is raised and put back; the system behind `HdVolume` (the platform's, a fake in the self-tests) |
| `match_events.c/.h` | What happens in a match, read from the game's state at the end of its step: a person's hit, a charge that filled, a charge being held; a ring for each reader |
| `hit_vibration.c/.h` | The runtime's own vibration for a hit: its options, the pulse of each shot, the pulse playing on each npad and how it joins the game's values |
| `hit_triggers.c/.h` | Each player's DualSense triggers in a match: the one a shot is made with gets harder as it charges and shakes at the hit; the bytes, behind `TriggerSink` |
| `pad_speaker.c/.h` | The game's own hit sounds on the speaker of the hitter's DualSense: which hit a sound is of, and its samples given in time, behind `SpeakerSource` and `SpeakerSink` |
| `vibration_note.c/.h` | The counts of the vibration values the game sends and their log (`MTF_DIAG_VIBRATION_LOG`) |
| `pad_dsu.c/.h` | Motion from a DSU server for a device without a gyro: the client's thread, the protocol (from mkw-recomp, `THIRD_PARTY_NOTICES.md`) |
| `switch2_proto.c/.h` | The Switch 2 controllers' Bluetooth protocol: advertisements, commands, calibration, reports, motion, vibration packets (from mkw-recomp and mkw-neo, `THIRD_PARTY_NOTICES.md`) |
| `pad_switch2.c/.h` | Switch 2 controllers over Bluetooth LE: the radio's thread and the connecting one, pairing, a device for each controller or pair of Joy-Con 2 (`docs/dev/reference/switch2-bluetooth.md`) |
| `rumble.c/.h` | Plain rumble: the console's vibration values on two rumble motors, mkw-recomp's mixer, curve, strength and timing (ported, `THIRD_PARTY_NOTICES.md`), one state per controller |
| `pad_gamepad.c/.h` | The gamepad Adapter: a gamepad's description and a source of readings in, a `PadDevice` out (its row, the mapping, its vibration to RenHDrum or to plain rumble, player lights); the source is `pad_sdl.c` or a self-test's synthetic device |
| `pad_sdl.c` | SDL3 loaded at run time on a thread of its own ("gamepads"): hot-plug, readings every 2 ms, rumble and player numbers applied, unknown joysticks' fallback mapping, identities, RenHDrum's bridge behind `pad_hd.c`'s routing, the player options settled once the start's gamepads are found; `--list-controllers`' lines |
| `pad_script.c` | The scripted Pro Controller: `--pad-script <file>[;<file>...]`, steps by time since the run started (buttons, sticks, motion, OFF) |
| `pad_keyboard.c` | The keyboard of the game's window as a Pro Controller |
| `input.c/.h` | The devices of a run, from the options; the player options parsed and checked; input's part of the settings (`input_settings`: the players' and keys' checks, npad's applier); the start of the sampling; `--list-controllers`; player 1's controller for the button icons (`input_player1_look`, `input_look_observe`) |

Self-tests: `input-pad-script`, `input-maps`, `input-hid-shmem`, `input-players`, `input-six-axis`,
`input-joycons`, `input-stand-in`, `input-families`, `input-rumble`, `input-hd-routing`,
`input-hd-volume`, `input-hd-page`, `input-hid-service`, `input-choices`,
`input-session-order`, `input-look`, `input-on-read`, `input-ask`, `input-short-presses`, `input-filter-disconnect` (`runtime/tests/test_input.c`), `input-match-events`,
`input-hit-vibration`, `input-hit-triggers`, `input-hit-speaker` (`runtime/tests/test_hits.c`), `input-dsu-packets`, `input-dsu-client`
(`runtime/tests/test_dsu.c`), `input-switch2-*` (`runtime/tests/test_switch2.c`).

## Locks and threads

Lock order, outer first: `npad.c`'s lock, then `hid_shmem.c`'s, then the kernel's (`kern_shmem_write`,
`kern_event_signal`); `pad_sdl.c`'s lock is a leaf after `npad.c`'s (a gamepad's `sample` takes it to copy its
reading), and so is `pad_dsu.c`'s; SDL's and RenHDrum's own locks are leaves below ours (`rh_vibration_for` is called with `npad.c`'s lock held).
A device's `sample`, `vibrate` and `set_player` run with `npad.c`'s lock held and must not call into `npad.c`. The
gamepads thread adds and removes devices (`npad_device_add`, `npad_device_remove`) with no lock of ours held. The
platform's key state and focus are atomic. The observer lock protects key callback lifetime. The npad
lock protects the input filter and its context. The UI takes its pad lock inside that filter and
releases it before waking its thread. An idle SDL wait takes only its own lock.
With `input-on-read` the game's thread makes rounds too (`npad_read`): it first waits for the gamepads thread, at most
1 ms and with no lock of ours held (that thread may need `npad.c`'s), then takes `npad.c`'s lock as the
sampling thread does.

| State | Owner | Read by |
|---|---|---|
| players, npads, devices, the application's settings | `npad.c`, under its lock | hid's IPC threads, the sampling thread |
| the shared memory's bytes | `hid_shmem.c`, under its lock | the guest (read-only mapping), the self-tests |
| a keyboard key's state | the platform's window (`plat_key_set`) | the sampling thread consumes presses (`plat_keys_sample`), the UI reads held keys (`plat_key_down`) |
| the window's focus | the platform's window | the gamepads and sampling threads (`plat_input_session`) |
| the wait for the next scan with no open pads | `pad_sdl.c`, under `idle_lock` alone, no nested locks | the exit path sets the atomic stop request and tries the lock to wake the worker |
| the readings the game asks for (`GpAsk`) | atomics (`pad_gamepad.c`); `idle_lock` only to wake the worker | the game's thread asks, the gamepads thread answers |
| SDL and the open gamepads | the gamepads thread (`pad_sdl.c`) | nobody else; `--list-controllers` uses SDL on the main thread instead |
| a gamepad's last reading, its rumble and player-number requests | `pad_sdl.c`, under its lock | the sampling thread (through the device) |
| the DSU server's last readings | `pad_dsu.c`, under its lock | the sampling thread (`dsu_motion`) |
| which controllers RenHDrum plays | `pad_hd.c`, the gamepads thread only (no lock) | any thread through `pad_hd_driven` (atomic); the device's own switch (`pad_gamepad_set_hd`, atomic) is read by hid's IPC and sampling threads |
| the players' devices and their change count | `npad.c`, under its lock (the count atomic) | the gamepads thread (`pad_hd_update`) |
| HD rumble's page: the shown options, the queue of the menu's changes, the controller in use | `pad_hd_page.c`: the list set once before it is published; the queue under its own lock (a leaf: no other lock taken inside, the source called outside it); the controller in use an atomic written by the gamepads thread | the menu's thread (reads, queueing), the gamepads thread (`pad_hd_page_pump`) |
| the match's events | `match_events.c`: written by the game's thread, no lock (a ring for each reader, the charge held in one atomic) | the vibration's ring under `npad.c`'s lock, the triggers' on the gamepads thread |
| the pulses playing | `hit_vibration.c`, under `npad.c`'s lock | the rounds and hid's IPC threads (`npad.c`) |
| the player options and session order | `npad.c`, under its lock | the menu, sampling and gamepad threads |
