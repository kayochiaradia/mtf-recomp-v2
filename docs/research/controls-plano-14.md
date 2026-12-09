# What plano-14 (controls, vibration, RenHDrum) read

Read 2026-12-09 for the coordinator's plano-14: plain rumble, RenHDrum's integration, the controller applet, our own
SDL3. The rules that resulted are in `../dev/reference/input.md`; the players' page is `../user/controllers.md`; what
ran on which device is `../tested/README.md`.

## Sources

| Project | Where | Version or commit | Licence | Use |
|---|---|---|---|---|
| mkw-recomp | `<home>\MarioKart8DeluxeRecomp\refs\mkw-recomp` | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | plain rumble ported (below, `THIRD_PARTY_NOTICES.md`) |
| RenHDrum | `build/deps/src/RenHDrum-0.7.2` (the pinned tag archive, `tools/build/deps.py`) | 0.7.2 | MIT OR Apache-2.0, docs `LICENSE-DOCS` | its integration guide (`docs/integration/recomp-games.md`, the checklist and sections 8 to 11), `switch2-games.md`, `ui-guidelines.md`, `integrations/recomp-c/README.md`, the bridge's `.h` and `.c` read for behaviour; the bridge is compiled unchanged |

## SDL 3.4.22 and Steam Input's virtual gamepad (V6)

Read in SDL's source release `SDL3-3.4.22.tar.gz` (https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/,
sha256 60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427, Zlib; read for behaviour, nothing copied):

- `src/joystick/SDL_gamepad.c` `SDL_ShouldIgnoreGamepad`: a Steam virtual gamepad
  (`SDL_IsJoystickSteamVirtualGamepad`, 28DE:11FF) is ignored unless `SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD` is
  set (under Wine it is then taken as filtered by Steam); otherwise `SDL_GAMECONTROLLER_IGNORE_DEVICES` (or its
  `_EXCEPT` form) ignores the devices it lists.
- `src/joystick/SDL_joystick.c` `SDL_ShouldIgnoreJoystick` applies that, and the joystick drivers call it before a
  device is added (`windows/SDL_xinputjoystick.c`, `SDL_dinputjoystick.c`, `SDL_rawinputjoystick.c`,
  `SDL_windows_gaming_input.c`, `hidapi/SDL_hidapijoystick.c`): an ignored device is never listed.
- Steam, starting a game with Steam Input on, sets the allow variable and lists the real controllers to ignore; a game
  started outside Steam gets neither, and its virtual gamepad is dropped. So SDL shows the real controller or Steam's
  virtual one, never both; `SDL_GetGamepadSteamHandle` is not 0 for Steam's.
- `SDL_steam_virtual_gamepad.c` reads Steam's `SteamVirtualGamepadInfo` file to give a virtual gamepad the real
  controller's type and name (so a virtual DualSense is a `PS5` type: the controller table would match it to the
  DualSense row).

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

## RenHDrum 0.7.2's bridge, read for behaviour

- `rh_attach(pad)` tracks the pad (up to 8, `rh_conn_pads`), ignores SDL virtual joysticks except a Switch 2 Pro
  Controller (057E:2069) and Steam Input stand-ins (`SDL_GetGamepadSteamHandle` not 0), and claims it when its family
  has an engine and the master switch (`rh_enabled`) is on: one Pro Controller engine, one Switch 2 Pro, a DualSense
  slot per pad, one Xbox, one Steam Controller. It calls SDL (`SDL_SendJoystickEffect`, the DualSense's audio device
  with `SDL_PumpEvents`): the host calls it on the thread that owns its gamepads.
- `rh_vibration(side, ...)` feeds every engine it holds, whichever player the value is for, and returns 1 only when
  every tracked pad is claimed. Its section 11, lesson 11: in local co-op attach only player 1's pad (dkb-pc-recomp,
  mkw-recomp). Here: `pad_hd.c` attaches player 1's only and moves it with player 1.
- `rh_detach(pad)` untracks the pad, sends its neutral packet, destroys its engine and, when no engine is left, joins
  the bridge's worker (`WaitForSingleObject(thread, 2000)`).
- `rh_set_enabled(on)` sets the master switch (and the store's `enable_hd_rumble`); off releases every engine but keeps
  the pads tracked, on attaches every tracked pad again. Called before `rh_load`, the host's value wins over
  `renhdrum.ini`'s (`rh_enabled_host_set`).
- `rh_shutdown()` releases every engine and joins the workers; safe more than once.
- `rh_option_count/at/get/set/reset`: the core's option table (`src/options.rs`, 38 rows in 0.7.2: key, English
  label and help, choices, kind, range, device bits 1 Switch / 2 DualSense / 4 Xbox / 8 Steam, tier, link, the row it
  requires, flags), its store and `renhdrum.ini` beside the program. `rh_option_set` applies at once
  (`rh_apply_settings_live`: it can detach a DualSense slot when its haptics go off, or attach a tracked pad again)
  and saves the file; `rh_option_reset` also calls `rh_set_enabled(1)`. `rh_status_line` returns one of nine fixed
  English sentences, or the load error.
- `renhdrum_demo_sample` (renhdrum.h; `src/demo.rs`): `RENHDRUM_DEMO_QUICK_PING` is a 0.6 tap on both bands of the
  left side for 150 ms, rest, the right side from 300 to 450 ms; the bridge does not wrap it: looked up in the DLL.
- `docs/integration/ui-guidelines.md`: the page's order (master switch and test, the controller in use, other
  controllers and advanced collapsed, the credit), the DualSense's Rumble type mapping, hiding rows without effect,
  `RENHDRUM_OPT_NEEDS_GAME_LAYER` / `_NEEDS_GAME_AUDIO` hidden by a host without them. Its English labels were the base
  of ours; the Vietnamese column was not used.
