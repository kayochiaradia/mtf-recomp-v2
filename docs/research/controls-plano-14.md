# What plano-14 (controls, vibration, RenHDrum) read

Read 2026-12-09 for the coordinator's plano-14: plain rumble, RenHDrum's integration, the controller applet, our own
SDL3. The rules that resulted are in `../dev/reference/input.md`; the players' page is `../user/controllers.md`; what
ran on which device is `../tested/README.md`.

## Sources

| Project | Where | Version or commit | Licence | Use |
|---|---|---|---|---|
| mkw-recomp | `<home>\MarioKart8DeluxeRecomp\refs\mkw-recomp` | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | plain rumble ported (below, `THIRD_PARTY_NOTICES.md`) |
| RenHDrum | `build/deps/src/RenHDrum-0.7.2` (the pinned tag archive, `tools/build/deps.py`) | 0.7.2 | MIT OR Apache-2.0, docs `LICENSE-DOCS` | its integration guide (`docs/integration/recomp-games.md`, the checklist and sections 8 to 11), `switch2-games.md`, `ui-guidelines.md`, `integrations/recomp-c/README.md`, the bridge's `.h` and `.c` read for behaviour; the bridge is compiled unchanged |

## mkw-recomp's plain rumble (ported)

`runtime/sdk/ov/ov_input.c` (whose header says it was adapted from MacNativeGames' totk `input.c` and `hid_feedback.c`
@ b75be8cf, MIT; the rumble mixer is mkw-recomp's own) answers `nn::hid`'s vibration functions by name and plays each
player's values on its gamepad's two motors:

- `light_share(f)`: the share of a band at f Hz for the light (high-frequency) motor: 0 at 160 Hz and below, 1 at
  320 Hz and above, `log2(f / 160)` between.
- `rumble_update(player, now)`: per side, the heavy part `sqrt((al (1 - sl))^2 + (ah (1 - sh))^2)` and the light part
  `sqrt((al sl)^2 + (ah sh)^2)`; the stronger side's value for each motor; a side whose last value is older than
  250 ms (`RUMBLE_STALE_NS`) is silent; send when changed (at most every 10 ms, `RUMBLE_MIN_GAP_NS`, a stop at once)
  or, unchanged and playing, every 50 ms (`RUMBLE_REFRESH_NS`), each send for 250 ms (`RUMBLE_MS`); player 1's motors
  stay silent while RenHDrum plays its gamepad.
- `runtime/input/input.c` `rumble_motor(a, curve, strength)`: `pow(min(a, 1), curve) x strength x 65535`, saturating,
  0 for no amplitude or no strength. Defaults (`runtime/core/base/cfg.c`): `MKW_RUMBLE_STRENGTH` 130 (0..300),
  `MKW_RUMBLE_CURVE` 0.6 (0.2..1.5).
- `renhdrum_send`: player 1's raw values to RenHDrum, neutral while vibration is not permitted or the strength is 0.

What changed here: one `Rumble` state per controller, owned by the gamepad Adapter (`pad_gamepad.c`), instead of one
per player in the service layer; the timing runs on hid's sampling rounds (every 4 ms, a value stamped with the round
that first sees it, so within 4 ms of mkw-recomp's); the racing-wheel and trigger outputs are left out (no such device
here); a value that is not a finite number becomes the console's neutral one (mkw-recomp does that in its `play`). The
curve stays mkw-recomp's default, not a setting.
