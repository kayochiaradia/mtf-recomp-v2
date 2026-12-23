# Switch 2 controllers over Bluetooth

The Pro Controller 2 and the Joy-Con 2 speak Bluetooth Low Energy with services of their own: neither Windows nor
Linux makes a gamepad of them, and SDL 3.4.22 reads them by USB only ([Gamepads](input.md#gamepads)). With
`switch2-bluetooth` on (`MTF_SWITCH2_BLUETOOTH`, default off, live) the runtime talks to them itself.

**Not tested with a real controller**: none was on the test PC. The protocol was played by a made-up controller (the
self-tests), the Linux transport by a made-up BlueZ, and the Windows transport received other devices' advertisements
(measured 2026-12-22, Windows 11, three companies' ids, six seconds each) but never connected.

It is off by default because the PC's one Bluetooth radio then also listens for advertisements while other controllers
use it. Whether a DualSense or an Xbox controller by Bluetooth notices was not measured.

## Parts

| File | What |
|---|---|
| `runtime/input/switch2_proto.c/.h` | the protocol, no thread and no system call: advertisements, commands, calibration, reports, motion, vibration packets |
| `runtime/input/pad_switch2.c/.h` | the session: two threads, pairing, a `PadDevice` for each controller or pair of Joy-Con 2 |
| `runtime/platform/plat_ble.h`, `win32/plat_win32_ble.c`, `linux/plat_linux_ble.c` | a Bluetooth LE central that knows no controller |

The protocol and both transports come from mkw-recomp, its protocol from mkw-neo (`THIRD_PARTY_NOTICES.md`).

## A controller's life

1. The "switch2" thread opens the radio and reads its events. A controller advertises with Nintendo's company id
   (`0x0553`), its product id and the address of the computer it was paired with: zeros while Sync is held, ours when a
   button calls us. One that calls another computer or a console is left alone.
2. The "switch2-link" thread connects, turns the command replies on, pairs one in Sync (our address and the key
   exchange, then "save"), reads the serial number and the calibration, turns the sensors on, asks for the short
   report interval (the descriptor `679d5510…` = `85 00`) and turns the reports on. One that fails is tried again
   after 10 s.
3. Its reports become readings, with the arrival time as the time of the motion sample. A left and a right Joy-Con 2
   become one pair, as two Joy-Cons do; a lone one is half a pair.
4. Every 15 ms the vibration values the game sent since the last packet go out, as HD rumble; the player lights once a
   second at most, when they changed. `rumble-strength` 130 sends the game's amplitudes as they are.
5. 500 ms without a report lets every button go; the end of the connection removes the device.

Identities are `057e:2069:s=<serial>` (Pro Controller 2) and `057e:2068:s=<left>-<right>` (a pair), in
`--list-controllers`' form, so the player options name them.

The user calibration of the second stick is read at `0x1FC060` (mkw-recomp) and at `0x1FC080` (SDL 3.4.22), and either
counts only with its mark `B2 A1`: the two sources disagree and no controller was there to ask.

## The transport

`plat_ble.h`: `plat_ble_next` is called on one thread; `connect`, `listen` and `describe` may wait and are called on
another; `write` never waits; `plat_ble_cancel` makes the waiting ones return, so the game closes at once.

- **Windows**: WinRT through its C interface (`BluetoothLEAdvertisementWatcher`, `GattSession`), no C++ and no SDK
  projection; links `runtimeobject`.
- **Linux**: BlueZ over the system D-Bus, with `libdbus-1.so.3` loaded when the option is turned on. Three connections
  to the bus, for signals, calls and writes: a thread that waits on a connection keeps others from sending on it, and
  with writes on the signals' connection a command took seconds to leave. A device BlueZ has reported gone is not sent
  `Disconnect`: it could arrive after the next `Connect` and end that.

## How to test it

- `--selftest=input-switch2-reports`, `-commands`, `-calibration`, `-motion`, `-vibration`: the protocol against bytes
  written by hand; `-pro`, `-joycons`, `-mute`: whole sessions against a made-up radio.
- Linux: `python3 tests/fake_bluez.py build/bin/linux-avx2/mtf-recomp-selftest` plays BlueZ and a Pro Controller 2 on a
  private bus: found, paired, read, vibrated, lost and found again. Not in the gate (it needs `dbus-daemon` and the
  system Python's `dbus` and `gi`).
- With a controller: turn the option on, hold Sync, and read the log's `switch2:` lines.
