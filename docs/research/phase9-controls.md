# What phase 9 (controls) read

Read 2026-12-07 for phase 9: `nn::hid` below the SDK, the players, the controller families, vibration, the player
options. The rules that resulted are in `../dev/reference/input.md`; the players' page is `../user/controllers.md`;
what ran on which device is `../tested/README.md`.

## Sources

| Project | Where | Version or commit | Licence | Use |
|---|---|---|---|---|
| switchbrew "HID services", "HID Shared Memory" | https://switchbrew.org | read 2026-12-07 | wiki | command ids and arguments, NpadButton, NpadAttribute, DeviceType, NpadSystemProperties, the shared memory's Switch 1 layout, six-axis handles. No code |
| this game's SDK (lifted) | `build/game/1.1.1` | 1.1.1 | (the game) | the shared memory's format (`InitializeSharedMemoryFormat`, `sdk+0x659a80`), the npad accessor (`sdk+0x63fd14`), the lifo reader (`GetNpadStates`, `sdk+0x640540`), `MergeSingleJoyAsDualJoy`'s tolerated results (`sdk+0x64d890`), command 133 behind `SetNpadJoyAssignmentModeSingle(u32 *, ...)` (vtable +0x248), command 214; read instruction by instruction |
| nxnative | `<home>\MarioKart8DeluxeRecomp\refs\nxnative` | read 2026-12-07 | (facts only, by the project's rule) | facts: Joy-Cons as dual or single npads and the controls of a single Joy-Con (`docs/reference/services.md`), handle style indices, six-axis samples 5 ms apart, a sensor at rest reading (0, 0, -1 G), the stick held inside AnalogStickMax's circle, setting npad ids again counting left-out players again |
| mkw-recomp | `<home>\mkw-recomp-src` | 6de36c19 | MIT | `runtime/input/motion_fusion.c` ported as `runtime/input/motion.c` (`THIRD_PARTY_NOTICES.md`); nothing else of its input taken |
| SDL3 | https://github.com/libsdl-org/SDL, release `SDL3-devel-3.4.22-mingw.tar.gz` and its source tarball | 3.4.22 (pinned by hash in `tools/build/deps.py`) | Zlib | the library itself, loaded at run time (`SDL3.dll` shipped beside the program); its source read for behaviour (below). No code copied |
| RenHDrum | its release `renhdrum-0.7.2` (source and Windows DLL) | 0.7.2 (pinned by hash) | MIT OR Apache-2.0 (with its NOTICE) | `integrations/recomp-c/renhdrum_recomp_bridge.c` compiled into the program, `renhdrum.dll` shipped beside it (`THIRD_PARTY_NOTICES.md`) |

## What SDL 3.4.22 does, read in its source

- Windows' joystick drivers by default: HIDAPI on, XInput on, DirectInput on, RAWINPUT off
  (`SDL_HINT_JOYSTICK_RAWINPUT`, default false), Windows.Gaming.Input off (`SDL_HINT_JOYSTICK_WGI`, default false).
- An Xbox controller on Windows reads through XInput: HIDAPI's Xbox One driver refuses Windows' HID paths
  (`\\?\HID#`, "a fake HID endpoint for XGIP controllers"); XInput's path is `XInput#<slot>`, with no serial.
- Serials: the HIDAPI drivers for the DualShock 4, the DualSense, the Switch Pro Controller and Joy-Cons, the Switch 2
  controllers, Xbox (GIP, not on Windows) set the controller's own (for Nintendo's, the Bluetooth address formatted
  `xx-xx-xx-xx-xx-xx`); others get the USB serial-number string when the device has one. A serial can arrive after
  the device is added; the identity is taken when the gamepad is opened.
- The Switch 2 controllers' driver reads them over USB through libusb (bulk endpoints) and refuses Bluetooth ("not
  supported over Bluetooth"). The released `SDL3.dll` for Windows has no `libusb` in it (searched for the name);
  since plano-14 C2 the project builds its own with libusb loaded at run time (`controls-plano-14.md#sdl-3422-with-libusb-c2`).
- The DualShock 3 through Sony's `sixaxis.sys` is behind `SDL_HINT_JOYSTICK_HIDAPI_PS3_SIXAXIS_DRIVER` (off by
  default); the PS3 driver gives an accelerometer only.
- Combined Joy-Cons (`..._COMBINE_JOY_CONS`) and upright single Joy-Cons (`..._VERTICAL_JOY_CONS`) are hints; a pair's
  sensors are `SDL_SENSOR_ACCEL_L`/`GYRO_L` and `_R`.

## Measured on the test PC

- SDL's gamepad layer took 0.03 to 5.03 s to start (`SDL_InitSubSystem(SDL_INIT_GAMEPAD)`), varying between runs of
  the same build; when it started on hid's sampling thread, the npads got no sample for 5 s (11,223 samples in a 50 s
  run instead of about 12,400). It now runs on a thread of its own.
- No gamepad connected; two DualSense controllers paired by Bluetooth, off. ViGEmBus is installed on the PC (not by
  this project, not used: the brief forbids installing drivers, and no virtual controller was created).

## What was written here, and why

- The controller table, the gamepad Adapter, the SDL hub, the identities and the player options: written for this
  project. A family is a row (`pad_map.c`); no code names a family.
- A non-Nintendo controller is a Pro Controller (FullKey) to the game: the first style of the set 0x1f the game
  supports that is one whole controller with both sticks and all of its buttons (Handheld is the console's own
  screen and controls; the Joy-Con styles split the controls).
- The face buttons follow the letter printed on them by default (the game shows letters); shapes go by position.
