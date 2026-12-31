# RenHDrum 0.9.1

- Source: <https://github.com/trzz1214/RenHDrum>, tag `v0.9.1` = commit `6a80e889`, read 2026-12-30.
- Licence: MIT OR Apache-2.0. Shipped: `renhdrum.dll` as released, its recomp C bridge compiled in with one patch
  (`tools/build/renhdrum-bt-pulse.patch`, `renhdrum-speaker-pad.patch`). Pins: `tools/build/deps.py`.
- Read: `integrations/recomp-c/bridge/renhdrum_recomp_bridge.c/.h` and its README, `src/options.rs`, `CHANGELOG.md`,
  `docs/integration/checklist.md`. The first reading, of 0.7.2, is in [controls-plano-14.md](controls-plano-14.md).

How this runtime uses it: [input.md, HD rumble](../dev/reference/input.md#hd-rumble).

## What changed for us since 0.8.0

- `rh_vibration_for(pad, ...)` (0.8.1): a value for one controller. It is what lets every player have HD rumble.
- `rh_detach` and `rh_set_enabled(1)` attach again, by themselves, every controller the bridge still tracks and does not
  play. A controller that must not be played must not be given at all.
- DualSense by Bluetooth: the rumble-only report (`0x32`) asks for a buffer of 64 instead of 255, for less delay; short
  write failures no longer drop it to plain rumble. With HD Haptics+ on, the report is `0x36` (rumble, triggers and
  the speaker's audio together): another path than the plain one.
- DualSense: taking the controller clears a motor power reduction another program left.
- The option table has 49 rows (`trigger_strength`, `trigger_sensitivity` and the speaker's taps among the new ones).
- `rh_trigger_test_start`: pulses the held triggers of every DualSense it plays.

## The nine rules of its checklist

| Rule | Here |
|---|---|
| 1. The library beside the program, loaded by full path | yes (the bridge does it) |
| 2. Refuse another ABI | yes (`RENHDRUM_CHECK_ABI` in the bridge) |
| 3. Optional, and no trace without the DLL | yes (`hd-rumble`, live; the hints are SDL's own) |
| 4. Leave `APPDATA` alone | yes (`renhdrum.ini` beside the program) |
| 5. No input lock held while calling it | **no**: values are given with `npad.c`'s lock held. The exit report now measures the slowest call; to be changed if it is ever long |
| 6. No page without the DLL | yes (capability `hd-rumble`) |
| 7. Triggers off on every exit | on the normal exit; a fatal one skips it ([known problems](../dev/reference/input.md#known-problems)) |
| 8. Respect the game's own triggers | the game has none |
| 9. Do not chop sounds on the speaker | yes: a hit's sound is sent whole (`pad_speaker.c`) |

## Each feature, in this game

| Feature | Used | Possible here |
|---|---|---|
| HD rumble on Switch Pro, Switch 2 Pro (USB), DualSense, Xbox One | yes, every player | one controller at a time of each kind but the DualSense (up to 8) |
| The options page and `renhdrum.ini` | yes | |
| HD Haptics+: triggers made from the vibration | offered, off by default; its speaker taps are held off | yes; the game vibrates little in play |
| `trigger_strength`, `trigger_sensitivity` | with Haptics+ | yes |
| Trigger test | with the test vibration | yes |
| Xbox trigger motors | the option is shown | not tried: no such controller at hand |
| Xbox reactive triggers | no | only with the bridge's effects on |
| Trigger presets and director (`rh_trigger_*`) | no | only with events from the game; the director follows one player |
| Kart profile (`rh_trigger_racing*`) | no | not for tennis |
| Game sounds on the DualSense's speaker | the hits (`pad-speaker`), only with HD Haptics+ on, which is off by default | yes: the bridge takes the class with the samples, so its classifier (BARS and BWAV) is not needed; not heard on a controller yet ([page](../dev/reference/input.md#hits-on-the-controllers-speaker)) |
| Haptics shaped by sound | no | not tried |
| Synthesised steps and materials | no | nothing here reports them |
| Linux library (experimental) | no | not tried |
| Joy-Con 2 and Switch 2 Pro by Bluetooth | no | our own link plays them ([page](../dev/reference/switch2-bluetooth.md)) |
| DualShock 4 on two motors (experimental) | no, plain rumble | yes, not planned |
| Steam trackpad tones | no | no device to test |
