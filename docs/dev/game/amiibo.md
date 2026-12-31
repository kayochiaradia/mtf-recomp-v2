# What the game does with amiibo

Facts about Mario Tennis Fever 1.1.1: measured on this runtime (`avx2`, `--gpu null`, 2026-12-07, route
`routes/free-play-rules.txt`), and read in its code (2026-12-30, marked **read**). The service that answers is `docs/dev/reference/services.md#nfpuser`.

## When the game opens nfp:user

Not at the boot and not in the main menu: the A that confirms "Regras da partida" in Free Play makes the game connect
to `nfp:user` (`GetServiceHandle` from `nro0+0x91be50`). The commands it then sends, once each:

| Time into the run | Command |
|---|---|
| 42.16 s | 0 `CreateUserInterface`, 0 `InitializeNfp`, 23 `AttachAvailabilityChangeEvent` |
| 46.06 s | 19 `GetState` |
| 46.65 s | 1 `FinalizeNfp` |

That run sent no `ListDevices`, no `StartDetection`, no tag command: it left the screen that follows the rules 4.5 s after
it opened, before the search began (**inferred**). The game looks for a tag on the choice of court.

## What it does with a tag

**Read.** The choice of court and ball (`nro0+0xBD2E00`) opens the search (`0x91BB40`; nothing else calls it) and closes it on
the way out (`0xBD2BFC`, or `0xB9B6DC` in a network room). A machine of 24 states runs once a step
(`0x91BC60`) and hands its calls to a thread of its own (`0x91B6C0`), at least 600 ms a batch:

1. It lists the readers and attaches the events of a tag that arrives and leaves.
2. It waits for the screen to ask (`0x91CA80`), then starts the detection (`0x91CC10`).
3. With a figure (`0x91CE50`): GetTagInfo, Mount (Rom only), GetModelInfo, GetCommonInfo, GetRegisterInfo, the
   application area (access id 0x0FF41E00, 4 bytes), Unmount. It stops at the first error; once the model was read the
   figure counts.
4. The result is at `nro0+0x17B9340`: 2 looking, 3 a figure it knows (the character at `0x17921C0`), 4 a valid figure
   without a use, 5 and 6 an error.

Twelve characters count, by their number, whatever the figure's series: Mario, Luigi, Peach, Yoshi, Rosalina, Bowser,
Bowser Jr., Wario, Donkey Kong, Toad, Daisy and Waluigi (`0x91B8A0`). The figure changes the **colour of the ball** and nothing else: `0xBD637C` passes the
character's number on, marked (+0x1000), and `0xBD6B60` (`0xB9B8A0` in a network room) turns it into one of the ball's
colours, 3 to 15, kept at `0x190E172`, with a sound. A figure without a use and an error (4 to 6) only play an error sound.
The colour goes back when the screen is opened again. The area is read, but nothing read so far depends on what it holds,
and nothing is written to the save.

## The game's amiibo library (static reading, 2026-12-07)

The NRO imports all 26 `nn::nfp` calls, and calls them through one wrapper table in `nro0` (functions at
`nro0+0x91be3c..0x91c530`, a table of their addresses at image offset 0x1708730, entries 0x10 apart), one wrapper per
operation: Initialize, Finalize, ListDevices, GetNpadId with AttachActivateEvent and AttachDeactivateEvent,
StartDetection, StopDetection, Mount, Unmount, CreateApplicationArea, OpenApplicationArea, GetApplicationArea,
SetApplicationArea, Flush, Restore, GetTagInfo, GetRegisterInfo, GetCommonInfo, GetModelInfo, the three amiibo-settings
applets (`StartNicknameAndOwnerSettings`, `StartGameDataEraser`, `StartRestorer`, each setting a flag byte at
`nro0+0x17b4dc0` while it runs), GetDeviceState and AttachAvailabilityChangeEvent. Two facts from the wrappers:

- **Mount**: ModelType 0 (amiibo), MountTarget 1 (Rom only), retried up to five times (a delay between) while the result
  is one of 2115-0088..0095, which the runtime never answers.
- **CreateApplicationArea, Flush, Restore** are retried the same way.

So the wrapper offers everything; the calls the game's own code reaches are those of the section above.

## Not yet known

No run has reached the search: one that stays on the choice of
court with a virtual amiibo (`--amiibo`) must show `StartDetection` in its log; without it, the screen's request
(`0x91CA80`) is what to look at.
