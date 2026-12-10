# What plano-14 (controls, vibration, RenHDrum) read

Read 2026-12-09 for the coordinator's plano-14: plain rumble, RenHDrum's integration, the controller applet, our own
SDL3 with libusb. The rules that resulted are in `../dev/reference/input.md`; the players' page is `../user/controllers.md`; what
ran on which device is `../tested/README.md`.

## Sources

| Project | Where | Version or commit | Licence | Use |
|---|---|---|---|---|
| mkw-recomp | `<home>\MarioKart8DeluxeRecomp\refs\mkw-recomp` | 6de36c19aea8e8818a0b20ae403e7e72a40a162a | MIT (Copyright (c) 2026 Adrià) | plain rumble ported (below, `THIRD_PARTY_NOTICES.md`) |
| this game's SDK | `build/game/1.1.1/exefs/sdk` (its symbol table and its code lifted by `recomp/`, read instruction by instruction) | 1.1.1 | Nintendo's: facts only | the controller applet's requests (below) |
| switchbrew | "Applet Manager services", "Controller Applet" (switchbrew.org/wiki, read 2026-12-09 and 10) | the pages as read then | facts | command ids, layouts, results |
| libnx | github.com/switchbrew/libnx `nx/source/applets/hid_la.c`, `nx/include/switch/services/applet.h` | master 846b36ed45ee65afaafc683edc77cb115b58c689 | ISC | the focus states and exit reasons, the controller applet's mode (facts; no code) |
| Ryujinx | `ISelfController.cs` in the bolucat/Archive mirror (`ryujinx/src/Ryujinx.HLE/HOS/Services/Am/...`) | 7a1d20cb8ebfba85c8ab5dbbdff404b73cba11e3 | MIT | the launchable event's behaviour (no code) |
| eden (yuzu line) | github.com/eden-emulator/mirror `src/core/hle/service/am/frontend/applet_controller.h/.cpp` | 630fe61372bf18e6868591d534a1cd207335484c | GPL-3.0 | one value read (the canceled result, 2); nothing else used |
| RenHDrum | `build/deps/src/RenHDrum-0.7.2` (the pinned tag archive, `tools/build/deps.py`) | 0.7.2 | MIT OR Apache-2.0, docs `LICENSE-DOCS` | its integration guide (`docs/integration/recomp-games.md`, the checklist and sections 8 to 11), `switch2-games.md`, `ui-guidelines.md`, `integrations/recomp-c/README.md`, the bridge's `.h` and `.c` read for behaviour; the bridge is compiled unchanged |
| SDL 3.4.22 (C2) | the source release `SDL3-3.4.22.tar.gz` (sha256 60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427, `tools/build/deps.py`) | release-3.4.22 | Zlib | `SDL3.dll` built with libusb and the RenHDrum SDL patches (below); its build scripts and HIDAPI layer read for behaviour |
| libusb 1.0.29 | the Windows release `libusb-1.0.29.7z` (sha256 964a3815...1521d) and the source release `libusb-1.0.29.tar.bz2` (sha256 5977fc95...70a85), both from github.com/libusb/libusb/releases/tag/v1.0.29 (hashes as the release page lists them) | v1.0.29 | LGPL-2.1-or-later | `libusb-1.0.dll` shipped unmodified, `libusb.h` and the import library used to build SDL3 (below) |
| SDL issue #14742 | github.com/libsdl-org/SDL/issues/14742 "SDL 3.4.0 and Switch 2 Pro controllers on Windows 11" (read 2026-12-10) | closed | (discussion) | how a libusb build of SDL names the DLL (`LibUSB_LIBRARY` as the import library's full path); a Switch 2 Pro read on Windows 11 by such a build |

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

## SDL 3.4.22 with libusb (C2)

The question: can our SDL3 read the Switch 2 controllers on Windows with libusb only as a separate, unmodified
`libusb-1.0.dll` that SDL loads (nothing LGPL compiled into our code)? Yes, with SDL's own option; built and checked
2026-12-10 (`../tested/README.md#sdl3-with-libusb-plano-14-c2`). Read in SDL's source release (above):

- The Switch 2 driver exists only with libusb: `src/joystick/hidapi/SDL_hidapijoystick_c.h` defines
  `SDL_JOYSTICK_HIDAPI_SWITCH2` under `#ifdef HAVE_LIBUSB`. The official MinGW `SDL3.dll` (`SDL3-devel-3.4.22-mingw`,
  used before C2) is built without it (no `SWITCH2` and no `libusb` string in it).
- `src/hidapi/SDL_hidapi.c` `SDL_libusb_required`: the GameCube adapter, the Switch 2 GameCube controller, Joy-Con 2
  (L), (R) and the Switch 2 Pro Controller are opened through libusb; the Windows HID backend skips them whether or not
  libusb is there (`RequiresLibUSB` is outside `#ifdef HAVE_LIBUSB`, `windows/hid.c` asks
  `HIDAPI_IGNORE_DEVICE`), so before C2 SDL's HIDAPI layer never read them on Windows. Every other device stays on
  Windows' HID backend (`SDL_HINT_HIDAPI_LIBUSB_WHITELIST`, default on where a platform backend exists).
- `src/joystick/hidapi/SDL_hidapi_switch2.c`: the driver takes the libusb device handle HIDAPI opened, finds the bulk
  endpoints of interface 1 and claims it (`claim_interface`); over Bluetooth it refuses ("not supported over
  Bluetooth").
- `CMakeLists.txt` option `SDL_HIDAPI_LIBUSB_SHARED` (default on where SDL can load libraries) and
  `cmake/sdlchecks.cmake` `CheckHIDAPI`: with it, `target_get_dynamic_library` (`cmake/macros.cmake`) reads the DLL's
  name out of the import library (`win32_implib_identify_dll`, with a dlltool: llvm-mingw's `llvm-dlltool` beside
  our clang) into `SDL_LIBUSB_DYNAMIC`, and `src/misc/SDL_libusb.c` opens that name with `SDL_LoadObject` and looks
  every function up; `SDL3.dll` does not import libusb. When the name cannot be read CMake warns ("Unable to extract
  dynamic library", issue #14742 with `LibUSB_LIBRARY` set to a folder) and the build loads nothing: `deps.py` gives
  the import library's full path and stops if the configuration lacks `SDL_LIBUSB_DYNAMIC "libusb-1.0.dll"`.
- `src/hidapi/SDL_hidapi_libusb.h` replaces the two inline helpers of `libusb.h` SDL calls
  (`libusb_get_string_descriptor`, `libusb_fill_interrupt_transfer`) with its own copies, of one and eight
  statements. So `SDL3.dll` takes from libusb's header only structure layouts, constants and those two small helpers:
  LGPL-2.1 section 5 (libusb's `COPYING`, lines 252-264: "only numerical parameters, data structure layouts and
  accessors, and small macros and small inline functions (ten lines or less in length)": unrestricted). Were section
  6 to apply, its (b) holds as well: the library is a separate DLL the user can replace with an interface-compatible
  one. Our code (`runtime/`) includes nothing of libusb.
- Section 4 asks that the library in object form go with its complete source, or with equal access to it from the
  same place: the source release goes beside the DLL (`libusb-1.0.29.tar.bz2`) with `COPYING`
  (`libusb-1.0.LICENSE.txt`), copied there by `tools/build/build.py` with the DLL.
- The build follows the official release's MinGW arguments (`build-scripts/release-info.json` "mingw" and
  `build-release.py`): shared only, relocatable, no tests, Release; the test library (`SDL3_test`, not shipped) left
  out, vendor info `mtf-recomp-v2`; plus `-DSDL_HIDAPI_LIBUSB=ON -DSDL_HIDAPI_LIBUSB_SHARED=ON`.

The follow-up Windows build applies RenHDrum 0.7.2's three SDL patches to a separate copy of the pinned SDL
source. Patch 0001 handles neutral and click packets, 0002 schedules HD writes around input, and 0003 accepts the
Switch 2 Pro controller's raw 64-byte effects. SDL 3.4.22 dropped the device mutex referenced in two context lines
of 0002. Those lines are omitted when applying it. The three extra Windows exports are marked explicitly and
checked in the DLL's export table. No controller hardware is needed for this build check.

The driver on Windows: libusb's Windows backend claims an interface only when WinUSB (or libusbK, libusb0) is that
interface's driver. Whether Windows binds WinUSB to the Switch 2 Pro Controller's interface 1 by itself (a device
asks for it with Microsoft OS descriptors) was not found: the controller's descriptors were not read, and no Switch 2
controller is on the test PC. Issue #14742 reports a libusb build of SDL 3.4.0 reading a Switch 2 Pro Controller on
Windows 11 without saying a driver was installed; that is one report, not a fact. Unknown, so the players' page says
what to expect either way and names no tool.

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

## The controller applet

Read 2026-12-09 and 10 for C1. The SDK's code is the authority; the others confirm or name what it does.

This SDK's client, instruction by instruction (addresses in the `sdk` module):

- `nn::hid::ShowControllerSupport` (`+0x6805b0`) builds `ControllerSupportArgPrivate` {u32 0x14, u32 0x430, u8 0, u8
  0, u8 mode 0, u8 caller 0, u32 `GetSupportedNpadStyleSet()`, u32 `GetNpadJoyHoldType()`};
  `ShowControllerStrapGuide` (`+0x6806d0`) the same with mode 1 and a default argument. Both call
  `nn::hid::detail::ShowControllerSupportCore` (`+0x6801d0`): abort on mode 2; `nn::applet::CreateLibraryApplet(&h,
  0x0100000c, 0)`; `nn::la::CommonArgumentsWriter` (version 1, size 0x20, library applet version 9,
  `SetPlayStartupSound`, pushed); the private argument (0x14) and the argument (0x430) pushed;
  `nn::la::StartLibraryApplet`; `CloseLibraryApplet`; `nn::la::PopFromOutChannel` of 0xc bytes: {s8 count, u32
  selected npad id at +4, u32 result at +8}; result 0 success, 2 2202-3102, anything else 2202-3101.
- `nn::applet::CreateLibraryApplet` (`+0x1c7990`): unless the flag at `0x7001c5f2e0` is set (only
  `nn::applet::SetCreatingSelfLibraryApplet` sets it; not imported), `+0x1c820c` gets `ISelfController` 9 (vtable
  +0x48), attaches it with manual clear and waits on it; then `ILibraryAppletCreator` 3 (vtable +0x38) with 0x10 bytes
  {u32 AppletId, u32 mode, u64 `GetThreadId()`}; the handle's set-up (`+0x1c7b60`) asks accessor 0 (+0x28); accessor
  160 only in mode 3; the handle +8..+0xb0 zeroed, AppletId and mode at +0x18 and +0x1c.
- `nn::applet::CreateStorage`: creator 10 (+0x40). `WriteToStorage`: `IStorage` 0 then `IStorageAccessor` 10;
  `GetStorageSize`: 0 then 0; `ReadFromStorage`: 0 then 11. `PushToInChannel`: accessor 100 (+0x88);
  `TryPopFromOutChannel`: accessor 101 (+0x90).
- `nn::applet::StartLibraryApplet` (`+0x1c7ee0`): accessor 90 (+0x80) with 0x20 bytes from the handle +0x98, whose
  first two bytes only `nn::applet::SetStreamPlayShareEnabled(handle, bool, bool)` (`+0x1c8f90`) sets (not imported);
  waits on the launchable event again; accessor 10 `Start` (+0x38) unless a hook at +0x2f8 is set; a failure aborts.
- `nn::applet::JoinLibraryApplet` (`+0x1c8560`): waits on the state-changed event, then accessor 30 `GetResult`
  (+0x50): 0 gives exit reason 0; module 128 description 22 (`0x2c80`) 1, canceled; 24 (`0x3080`) prints and gives 1;
  descriptions 21 to 29 otherwise 2, abnormal; anything else 2 or 10. `GetLibraryAppletExitReason` reads the handle
  +0x8c; `CloseLibraryApplet` destroys the events and lets the accessor go.
- Not on this path: accessor 1, 20, 25, 50, 60, 105, 120 and creator 0 (`RequestExit` callers are only in swkbd's
  modeless keyboard and `nn::applet`'s internals).

The others:

- switchbrew, "Applet Manager services": creator 0 `CreateLibraryAppletOld` {u32 AppletId, u32 mode}, 3
  `CreateLibraryApplet` (20.0.0+, adds a u64 "from the current-thread of the user-process which is using the cmd"),
  10 `CreateStorage`; accessor 90 unnamed (20.0.0+); `ISelfController` 9 `GetLibraryAppletLaunchableEvent`: "No input,
  returns an output event handle with autoclear=false."
- switchbrew, "Controller Applet": `ControllerSupportArg` (version 7 and later: 8 players, colours, explain texts of
  0x81 bytes), the private argument, the result info; take over "disconnects the controllers when not enabled".
- libnx `hid_la.c` (`_hidLaShow`): the applet created in the all-foreground mode, the popped result not checked
  ("Official sw would return different values for 2/{other values}"). `applet.h`: `AppletFocusState` 1 "Applet is
  focused.", 2 "Out of focus - LibraryApplet open.", 3 "Out of focus - HOME menu open / console is sleeping.";
  `LibAppletExitReason` Normal 0, Canceled 1, Abnormal 2, Unexpected 10.
- Ryujinx `ISelfController.GetLibraryAppletLaunchableEvent` signals the event at every call (a stub there); this host
  keeps one event signalled from its creation, which a waiter sees the same way.
- eden: `ControllerSupportResult { Success = 0, Cancel = 2 }`: the same value the SDK maps to canceled. In single
  mode it answers a player count of 1, otherwise the connected players; the strap guide completes with success. Read
  for these values only (GPL-3.0); nothing taken.

What was decided from these (`../dev/reference/services.md#library-applets`, `#the-controller-applet`): only the
commands on the SDK's path exist; what it never sends ends the run naming it; cancel is 2, the strap guide answers 0;
the application is out of focus (2) while the applet is in front; the screen and the rules for A and B are ours
(assumptions listed in `services.md#known-problems`).
