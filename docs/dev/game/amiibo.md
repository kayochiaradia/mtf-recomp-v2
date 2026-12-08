# What the game does with amiibo

Facts about Mario Tennis Fever 1.1.1, measured on this runtime (`avx2`, `--gpu null`, 2026-12-07, route
`routes/free-play-rules.txt`). The service that answers is `docs/dev/reference/services.md#nfpuser`.

## When the game opens nfp:user

Not at the boot and not in the main menu: the A that confirms "Regras da partida" in Free Play makes the game connect
to `nfp:user` (`GetServiceHandle` from `nro0+0x91be50`). The commands it then sends, once each:

| Time into the run | Command |
|---|---|
| 42.16 s | 0 `CreateUserInterface`, 0 `InitializeNfp`, 23 `AttachAvailabilityChangeEvent` |
| 46.06 s | 19 `GetState` |
| 46.65 s | 1 `FinalizeNfp` |

It sends no `ListDevices`, no `StartDetection`, no tag command on this screen: the library is brought up and shut
down around the screen that follows the rules (a scene change; the run goes on to 75 s with no other service asked).
So at this point the game only needs the service to exist and answer Initialize, Finalize and the availability event;
a tag is not looked for.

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

So the wrapper offers everything, but the table says nothing about which of its operations the game's own code reaches:
that is found by running. The game sends only the four commands of the table above on the rules screen; where it
searches for an amiibo is not found yet (not the rules screen: a run with a virtual amiibo given by `--amiibo` never
saw a `StartDetection`).

## Not yet known

Which screen searches for an amiibo (the main menu's amiibo entry, the character or court selection, a mode that
rewards one), which access id the game's application area carries and whether it reads the area at all. The Mount's
Rom-only target suggests that the game reads the model info and the common/register info only. These are for the next
run that reaches such a screen; the runtime has everything the wrapper can ask.
