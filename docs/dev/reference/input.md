# Input (hid)

## What it is

The game's controllers: the `hid` service (`nn::hid::IHidServer` and the interfaces it hands out), its shared memory
in the console's format, and the controller this runtime plugs into it: a Pro Controller on npad No1, idle or driven
by a pad script. The SDK's own `nn::hid` code runs lifted and reads the shared memory as on the console.

## How it works

### The shared memory

0x40000 bytes (`SharedMemoryHolder::Attach`, `sdk+0x65a1f0`), handed out by `IAppletResource` command 0 and mapped
read-only by the SDK (`runtime/input/hid_shmem.c`). Its format is this SDK's own
`nn::hid::server::InitializeSharedMemoryFormat` (`sdk+0x659a80`), read instruction by instruction: every lifo's
capacity is 17 (the input detector's 16 entries: 2), everything else zero. The device lifos start at 0x0, 0x400,
0x3400, 0x3800, 0x4c00, 0x4e00, 0x5000, 0x3e000 and 0x3ba00 (in the Switch 1 layout switchbrew documents, the first
four are the debug pad, touch screen, mouse and keyboard; the format code does not name them); the input detector's
entries at 0x5200 (16 of 0x80); the npad condition at 0x3e200.

Npad *i* is at 0x9a00 + *i* x 0x5000 (`NpadSharedMemoryAccessor::Attach`, `sdk+0x63fd14`); No1..No8 are 0..7,
Handheld (0x20) 8, Other (0x10) 9. In an npad: the style set at +0, the assignment mode +4, the full-key colour
`{attribute, main, sub}` at +8, the Joy-Con colours at +0x14, seven style lifos of common states at +0x28, 0x378,
0x6c8, 0xa18, 0xd68, 0x10b8, 0x1408 (full key, handheld, Joy-Con pair, left, right, Palma, system ext; 0x350 bytes
each), six-axis lifos from +0x1758 (0x708 bytes each), the device type at +0x4188, system properties +0x4190, button
properties +0x4198, battery levels from +0x419c.

A lifo is a 0x20-byte header `{?, capacity at +8, tail at +0x10, count at +0x18}` and its entries `{u64 sequence,
state}`. The SDK's reader (`GetNpadStates`, `sdk+0x640540`) takes the entry at `tail` and those before it, retries
while an entry's sequence is odd or changes under it, and wants consecutive states' sampling numbers to differ by
one. So a write makes the sequence odd, writes the state, makes it even, then moves `tail` and `count`.

### Sampling

A host thread samples every 4 ms while npad No1 has a controller: it asks the pad device for its state at the time
since the run started and pushes one entry into each of the npad's seven style lifos, all with the same sampling
number. The lifo of the style the controller shows gets the buttons and sticks with the attribute IsConnected; the
others get idle entries. A late host does not burst catch-up samples. The 4 ms period is not measured on a Switch 2
("Known problems").

### What each device shows

- Npad No1: the Pro Controller (style FullKey, device type FullKey, colours 0xFF323232 / 0xFFE6E6E6, the Joy-Con
  colour attribute "no controller", system properties: ABXY oriented, + and -, the d-pad; battery full). It connects
  when the game has activated npads, the supported styles include FullKey and No1 is a supported id; the npad's
  style-set update event is signalled at each change. `DisconnectNpad(No1)` takes it off until the next run.
- Every other npad, the touch screen, mouse, keyboard and debug pad: the format's empty lifos, what a docked console
  with nothing else connected shows (the touch screen is off when docked).
- Six-axis sensors: started and stopped, no samples written ("Known problems").
- Vibration: devices report a linear resonant actuator per side; values sent are taken and not played.

### Pad scripts

`--pad-script <file>` drives player 1 (`runtime/input/pad_script.c`). One step per line: `<seconds> <what>`, where
`what` is `-` (nothing held) or names joined by `+`: `A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LS RS` and
`LX=<v> LY=<v> RX=<v> RY=<v>` (sticks, -1..1). A step holds until the next; `#` starts a comment; times must not go
back; a bad line is fatal with its number. Without a script the controller is connected with nothing pressed.

```
# tap A at 2 s, then hold the left stick half up from 3 s
2.0 A
2.1 -
3 LY=0.5
```

(Phase 5a3.) Two scripts take the game from the start to the main menu, measured and kept with the game's notes:
`docs/dev/game/routes/main-menu-new-save.txt` (an empty `save-dir`) and `main-menu.txt` (a save that exists); what
each step does on screen is `docs/dev/game/boot.md#routes`.

### The hid service

`runtime/sdk/services/hid.c`, one table row per command. `IHidServer`: 0 CreateAppletResource; 1, 11, 21, 31
Activate{DebugPad,TouchScreen,Mouse,Keyboard} (nothing to update); 66, 67, 79 Start/StopSixAxisSensor,
SetGyroscopeZeroDriftMode (handle checked: style index 3..7, a valid npad, device 0..2); 100, 101
Set/GetSupportedNpadStyleSet; 102 SetSupportedNpadIdType (the ids as an X buffer); 103, 109 ActivateNpad(WithRevision);
106 AcquireNpadStyleSetUpdateEventHandle; 107 DisconnectNpad; 120, 121 Set/GetNpadJoyHoldType; 122..124 Joy-Con
assignment modes (npad id checked as `VerifyValidNpadId` does); 125 MergeSingleJoyAsDualJoy and 130 SwapNpadAssignment
(npads with no controller stay as they are; moving a connected controller is fatal, not implemented); 128, 129
Set/GetNpadHandheldActivationMode; 200 GetVibrationDeviceInfo; 201, 206, 214 vibration values (214: the Switch 2
form, sent by `FlushEnqueuedVibrationValues`; switchbrew names no 214 yet); 203 CreateActiveVibrationDeviceList (its
command 0 ActivateVibrationDevice); 211 IsVibrationDeviceMounted; 1004 SetTouchScreenResolution. The session reports
a pointer buffer of 0x1000 bytes: the SDK refuses to send command 102's X buffer without one.

## What the console does

The system's hid process samples the controllers and writes the shared memory; the SDK only reads it. Controllers
connect and disconnect, Joy-Cons pair, and the applet decides which npads exist.

## What we do the same and where we differ

- Same: the shared memory's format and the lifo protocol, written so the SDK's own reader accepts it; the command
  table's checks; the style-set event; vibration device answers.
- Different: one controller, fixed on No1; sampled by a host thread at an assumed period; six-axis lifos stay empty;
  vibration is not played; no controller applet.

## Options

| Option | Variable | Default | Meaning |
|---|---|---|---|
| `pad-script` | `MTF_PAD_SCRIPT` | (none) | a pad script for player 1's Pro Controller; empty: connected, nothing pressed |

## How to test it

Self-tests (`runtime/tests/test_input.c`):

- `input-pad-script`: a script's steps at their times, a stick value, the device's style.
- `input-hid-shmem`: the shared memory mapped as the SDK maps it; the capacities of the format; no controller before
  ActivateNpad; then FullKey on No1, the style event signalled, the colours and device type; after 30 ms of
  sampling, the newest entry read with the SDK's protocol shows the controller connected and the handheld lifo idle,
  with consecutive sampling numbers.
- `input-hid-service`: every `IHidServer` command through `st_call` (style and id lists, the X buffer, hold type,
  assignment modes, six-axis handles, vibration info, mounted state and values, the vibration device list,
  handheld activation mode, merge and swap of empty npads, touch resolution, refused arguments), then DisconnectNpad
  clears No1 and signals its event; `friend:u` 0 (`services.md#friendu`).
- Game run: `hid: Pro Controller (script) connected to npad No1` and the sample count at exit.

## Known problems

- Assumption: the sampling period of 4 ms (not measured on a Switch 2).
- Assumption: the Pro Controller's colours.
- Assumption: the pointer buffer size 0x1000 (the console's was not read; it holds every request this SDK sends).
- Six-axis sensors are started but their lifos stay empty: a game that reads motion would see none.
- Moving a connected controller between npads (merge, swap) is not implemented: fatal with its name.

## Code files

`runtime/input/pad.h`, `pad_script.c`, `hid_shmem.c/.h`; `runtime/sdk/services/hid.c`; `runtime/tests/test_input.c`.
