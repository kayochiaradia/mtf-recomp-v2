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

## Not yet known

Where the game searches for an amiibo, if it does (the main menu's amiibo entry, the character or court selection,
a mode that rewards one), and which commands it sends then. The next sections are written when measured.
