# System services (IPC)

## What it is

The system services the game's SDK talks to through IPC: `sm` hands out sessions by name, and each service answers
its commands. They are host code in `runtime/sdk/services/` (one file per service), served at the IPC boundary
(decision 0004): the SDK's own client code runs lifted and sends the same messages it sends on the console.
`runtime/sdk/ipc/ipc.c` parses and builds the messages, keeps sessions and domains, answers the control requests, and
reports every service and command reached.

## How it works

### Messages

A request is the HIPC message in the thread's TLS (0x100 bytes at `TPIDRRO_EL0`), or in the user buffer for
`SendSyncRequestWithUserBuffer`: the header, a process id if sent, copy and move handles, X/A/B/W buffer descriptors,
the raw data. Inside the raw data, CMIF (the `SFCI`/`SFCO` header, command id, arguments; domain messages with their
object id) or, for `sm:`, TIPC (the command id in the header's type field). The handler reads its arguments
(`ipc_in`), writes its outputs (`ipc_out`), and adds copy or move handles and output buffers; `ipc.c` writes the reply
in the same format. Results are Horizon's (each service's module). A malformed message is a fatal error (exit 79)
with its words in the log.

Control requests (HIPC type 5): 0 `ConvertCurrentObjectToDomain` (the session becomes a domain; the object gets id 1),
2 and 4 `CloneCurrentObject(Ex)` (a new session to the same object; on a domain session the clone shares the domain,
so object ids stay valid through it), 3 `QueryPointerBufferSize` (each interface's answer: 0, but 0x1000 for `hid`
and, since phase 5a3, 0x800 for `fsp-srv`).
Domain requests reach the object by id; a domain close (CMIF type 2) releases it.

**Every service and command reached is logged once** (`ipc: first <service> cmd <id> <name>`) and counted; the run's
end lists them in first-reached order (`ipc report:`, `kernel.md#boot-report`). An unknown command, service or
control request is a fatal error naming the service, interface and command id, with the message's size, handles and
buffers and the guest caller's frames (exit 79). `trace-ipc` logs every request.

### sm

The named port `sm:` (TIPC since firmware 12). 0 `RegisterClient` (with the process id), 1 `GetServiceHandle(name)`:
checks the name against the NPDM's service access list (46 names for this game; a trailing `*` matches a prefix) and
returns a move handle to a new session. A name the NPDM does not allow gets NotAllowed, as on the console; a name it
allows that this host does not implement is a fatal error naming it (exit 79), never a made-up answer. A service that
is opened but has no commands yet would open as on the console (domains and control requests work) and its first
command would be a fatal error naming it; none is left in that state.

### lm

`lm` 0 `OpenLogger` gives an `ILogger`: 0 `Log` parses the SDK's log packets (header and chunks) and writes their text
to the run's log; 1 `SetDestination`. A retail console keeps these packets nowhere the game sees.

### appletOE

The application's view of the applet manager: 10 `OpenApplicationProxy2` (0 `OpenApplicationProxy` too) gives
`IApplicationProxy`, whose commands hand out the other interfaces: 0 `ICommonStateGetter`, 1 `ISelfController`, 2
`IWindowController`, 3 `IAudioController`, 4 `IDisplayController`, 10 `IProcessWindingController`, 11
`ILibraryAppletCreator`, 20 `IApplicationFunctions`, 40 performance functions and 60 graphics scaling functions (Switch
2), 1000 `IDebugFunctions`. The answers are those of an application launched in focus, docked: the message queue
starts with 15 (focus state changed) and 1 (change into foreground), as an application finds at launch (the documented
behaviour of Ryujinx's AppletStateMgr); `GetEventHandle` is a copy handle to the queue's event; `ReceiveMessage` pops
one; `GetCurrentFocusState` 1 (in focus); operation mode 1 (docked), performance mode 1. Settings the game makes (focus
handling, out-of-focus suspending, CPU boost mode 66, request exit 900, screen sharing audio 2400) are stored.
`IApplicationFunctions` 130 gives the GPU error event (never signalled). Commands 320 and 321 (unnamed on switchbrew,
named here after their SDK callers: screenshot and recording initially enabled, screen sharing enabled) are answered
enabled: the console takes them from the title's control data, which a `.nup` does not carry.

After the NRO is mapped, the game's start-up asks for more of the same state:

- `IApplicationFunctions` 1 `PopLaunchParameter(kind)`: kind 1 (UserChannel) is empty (NoStorage, 128-2: launched
  from the HOME menu, no program pushed anything); kind 2 (PreselectedUser) gives, once, an applet storage of 0x88
  bytes: magic `0xC79497CA`, the byte 1, padding, the user's id, 0x70 zero bytes (the layout as libnx's `acc.c`
  documents it, ISC; facts only). The game opens its user only with `TryOpenPreselectedUser` and imports no user
  selector, so it is launched with a preselected user. Any other kind is a fatal error naming it.
- 21 `GetDesiredLanguage`: the game's language closest to the system language ([below](#the-games-language)) as a
  LanguageCode.
- 23 `GetDisplayVersion`: the 0x10-byte version string; the console copies the control data's, which a `.nup` does
  not carry; the version this build was generated for (`1.1.1`), as the game shows it, is the answer.
- 210 (unnamed on switchbrew, 20.0.0+; named here after its SDK caller, `GetOperationModeChangedEvent`): a copy
  handle to an event the SDK's `nn::oe` operation-mode cache polls; never signalled, because the profile is selected at boot.
- `ICommonStateGetter` 5 `GetOperationMode` and 6 `GetPerformanceMode` report 1/1 (docked/boost) or 0/0 (handheld/normal), from the saved console profile.
- `ICommonStateGetter` 60 `GetDefaultDisplayResolution` (phase 5a2): 1920x1080 docked, 1280x720 handheld, as
  switchbrew gives the Switch's (nxnative answers a Switch 2 game the same). Assumption: the Switch 2 answers alike;
  a Switch 2 trace of the command would verify it. 61 `GetDefaultDisplayResolutionChangeEvent`: a copy handle to an
  event never signalled (the mode never changes here).
- (Phase 5a3) `IApplicationFunctions` 22 `SetTerminateResult(u32)`: the result the process ends with, which the
  console keeps for the error report after an abort. The SDK's abort observer sends it just before `svcBreak`, so it
  is logged in the console's 2XXX-YYYY form (`appletOE: the game set its terminate result ...`) and answered with
  success, no output (switchbrew). Reached once, on the abort the pointer buffer caused (fsp-srv, below).
- (Phase 5a3) `ISelfController` 62 `SetIdleTimeDetectionExtension(u32)`: stored, success, no output (switchbrew). On
  the console it says how much longer to wait without input before the screen dims and the console sleeps (0 none,
  1 extended, 2 extended without limit); a PC has no such idle detection. The game sets 0 after 30 s without input in
  the main menu.
- `ISelfController` 1 `LockExit`, 2 `UnlockExit` (phase 5a2): stored. With the exit locked, a close request comes as
  message 4 (ExitRequest) for the application to answer, as on the console; (plano-10) closing the window is that
  request: `applet_exit_request` queues message 4, `applet_exit_wait` waits for the `UnlockExit` that answers it
  (`window.md#closing`).
- `ISelfController` 11 `SetOperationModeChangedNotification`, 12 `SetPerformanceModeChangedNotification`: stored (a
  message would be queued on a change; none happens).
- `ISelfController` 9 `GetLibraryAppletLaunchableEvent`: a copy handle to one event, always signalled
  ([Library applets](#library-applets)).
- `IGraphicsScalingParametersFunctions` (Switch 2) 1050 `SetGraphicsScaleChangedNotificationEnabled`: stored; 10
  `GetGraphicsScalingParameters`: 12 bytes, `{10, 0, 0}`. The SDK's `nn::oe::GetCurrentGraphicsScale` maps the first
  word 10/20/30 to scale 0/1/2 and aborts on anything else; 10 is scale 0, the whole GPU. No SDK function the game
  imports reads the other two words (their meaning is not known); they are zero.
- `ISelfController` 2000 (Switch 2, switchbrew: "No input. Returns an output TIPC handle to GraphicsSupervisor") is
  **not implemented**; since phase 5a it is not reached (`nv::InitializeGraphics` is an SDK override,
  `vi.md#the-graphics-system`).

Added with the system services batch (2026-12-08), both on `IApplicationFunctions`:

- 50 `GetPseudoDeviceId` (switchbrew: no input, a 0x10-byte `nn::util::Uuid`). The same on every call and run: made
  from the user's Uid (kept by the host) and a label, written as a version 4 UUID. Differences: the console's value is
  its own per-application id; the derivation and the version bits are not known (assumed), so it is stable for the
  saves' lifetime and a new data folder is a new "console". Nothing reveals the computer.
- 190 `SendServerMaintenanceOverlayNotification(PosixTime start, PosixTime end)` (switchbrew: two times in, nothing
  out, the second may be 0): accepted and logged; the HOME overlay does not exist here. A request shorter than 0x10
  bytes is `R_INVALID_SIZE`.

`nn::oe::GetProgramTotalActiveTime` is not answered: the command it sends could not be identified (the survey's
slot-based match names ICommonStateGetter 300, which switchbrew documents as `GetSettingsPlatformRegion`, and
IApplicationFunctions 121, `ClearUserChannel`). If it sends a command, the first one reaching the host stops the run
naming it.

### Applet storages

`IStorage` and `IStorageAccessor` (`applet_storage.c`): byte buffers AM hands between programs; here the launch
parameter and a library applet's arguments and answer. `IStorage` 0 `Open` gives the accessor; a second open while one
is open is 128-502. `IStorageAccessor` 0 `GetSize`, 10 `Write(offset, A buffer)` and 11 `Read(offset, B buffer)`: the
buffer's whole size at `offset`; past the end is 128-503. The accessor keeps its storage alive.

### Library applets

`applet_library.c/.h`. A library applet is a program the console's applet manager runs in front of the application at
its request (the controller applet, the keyboard, the error viewer). This SDK's client (`nn::applet`, `nn::la`) reaches
it through `IApplicationProxy` 11 `ILibraryAppletCreator`; what it sends was read in its code, instruction by
instruction (`../../research/controls-plano-14.md#the-controller-applet`):

1. `nn::applet::CreateLibraryApplet` waits on `ISelfController` 9 `GetLibraryAppletLaunchableEvent` (switchbrew: an
   event, autoclear off; here one event, signalled from its creation: an applet can always be launched, as Ryujinx
   answers), sends creator 3 `CreateLibraryApplet` (20.0.0+: `{u32 AppletId, u32 LibraryAppletMode, u64 the calling
   thread's id}`) and asks the new `ILibraryAppletAccessor` for 0 `GetAppletStateChangedEvent`.
2. `nn::la`'s channels write each argument into a storage of the creator's (10 `CreateStorage`, then `IStorage` 0
   `Open` and `IStorageAccessor` 10 `Write`) and push it: accessor 100 `PushInData`.
3. `nn::applet::StartLibraryApplet` sends accessor 90 (unnamed on switchbrew, 20.0.0+; named here
   `SetStreamPlayShareParameters` after the SDK function that sets its first two bytes,
   `nn::applet::SetStreamPlayShareEnabled`, which this game does not import: 0x20 zero bytes; kept, logged when not
   zero), waits on the launchable event again, then sends 10 `Start`.
4. `nn::applet::JoinLibraryApplet` waits on the state-changed event, then reads 30 `GetResult` (0: the applet ended
   normally, whatever the player chose); `nn::la` pops the answer: 101 `PopOutData` (128-2 when there is none).

The applet runs on a host thread of its own from `Start`; the state-changed event is signalled when it ends. While it
runs the application is out of focus: message 15, then `GetCurrentFocusState` answers 2 ("out of focus, a library
applet open", libnx's `AppletFocusState`), and 1 again before the event is signalled (`applet_focus_library_applet`;
the settings menu's 3 comes first while it is open, `ui.md#pause`). Closing the accessor while its applet runs (the
SDK closes it only after the join) asks the applet to end and waits for it.

What the SDK never sends ends the run naming it (exit 79), as an IPC command this host does not answer: an AppletId
with no applet here (the game also imports `nn::err::ShowError` and `nn::swkbd::ShowKeyboard`: their first call stops
the run with the id), a second `Start`, `GetResult` before the applet ended. The commands off the SDK's path (accessor
1, 20, 25, 50, 60, 105, 120; creator 0) are not implemented. A malformed request is answered as the other services
answer one: a short input `R_INVALID_SIZE`, `PushInData` of an object that is not a storage `R_INVALID_HANDLE`,
`CreateStorage` of a negative size or past 1 MiB `R_INVALID_SIZE` (the 1 MiB limit is ours: the console's is not
known; this game's largest storage is 0x430 bytes).

### The controller applet

`applet_controller.c/.h` (its screen: `ui.md#the-controller-applet`). AppletId 0x0100000c, behind
`nn::hid::ShowControllerSupport` and `ShowControllerStrapGuide`. The game shows it when a player's controller goes
away during a match and when Free Play needs more controllers than are connected (the old project's runs). The SDK
(`nn::hid::detail::ShowControllerSupportCore`, `sdk+0x6801d0`) pushes three storages: `nn::la`'s common arguments
(0x20 bytes, library applet version 9), `ControllerSupportArgPrivate` (0x14 bytes: its size, the argument's size
0x430, two flags, the mode, the caller, the supported style set, the Joy-Con hold type) and `ControllerSupportArg`
(0x430 bytes, switchbrew's layout of version 7 and later: 8 players). It pops one storage of 0xc bytes:
`{s8 player count, 3 bytes, u32 selected npad id, u32 result}`, and turns result 2 into 2202-3102 (canceled) and any
other non-zero result into 2202-3101.

Mode 0, controller support:

- The request: the minimum and maximum of players (clamped to 0..max and 1..8), single mode (one player: both 1),
  take over (when off, every controller of No1..No8 is disconnected first, as `DisconnectNpad` does: each joins again
  at a press, in order), the players' identification colours and explain texts (shown on the screen).
- While the applet is in front the game reads no buttons or sticks (`npad_applet_hold`); controllers join, leave and
  change hands as anywhere (`input.md#players`).
- A confirms once at least the minimum of players (one for a minimum of 0) is on No1..No<max>; B cancels. A press
  counts as it goes down, and only in a look at the controllers where the players did not change: a controller's
  joining press is not also the answer. A or B held when the applet opens counts once let go and pressed again. Then
  the applet waits (at most 2 s) for A and B to be let go: the press that closed it is not the game's.
- On confirm, the players past the maximum are left out (`hid_npad_keep_players`).
- The answer: result 0 on confirm, 2 on cancel (the value the SDK maps to canceled; emulators of the yuzu line answer
  the same); the count of players on No1..No8 (1 in single mode); the selected npad: the lowest player's.

Mode 1, the strap guide (the SDK's default argument): the screen tells how Joy-Con straps go on; A or B closes it;
result 0. Any other mode, or a storage of another size, ends the run naming it (the SDK aborts on mode 2 itself).

### acc:u0

`IAccountServiceForApplication` (`account.c`) over one user (`account_store.c`, `saves.md#the-user-account`):

| Command | Answer |
|---|---|
| 0 `GetUserCount` | 1 |
| 1 `GetUserExistence(uid)` | whether it is that user |
| 2 `ListAllUsers` (C buffer) | the user, then zero ids up to the buffer's size (at most 8, `UserCountMax`) |
| 5 `GetProfile(uid)` | an `IProfile`: 0 `Get` (the 0x80-byte UserData, zero: a Mii icon, id 0, and the 0x38-byte ProfileBase), 1 `GetBase` (the ProfileBase), (phase 5a3) 10 `GetImageSize` (u32) and 11 `LoadImage` (as much of the image as the B buffer holds, and its whole size as a u32: `nn::account::LoadProfileImage` reads it as the size); the image is `saves.md#the-users-profile-image`; an unknown user is 124-100 |
| 100, 140, 160 `InitializeApplicationInfo(V0, -, V2)` | needs the process id sent with the request (else InvalidHandle); the console learns the application from it |
| 101 `GetBaasAccountManagerForApplication(uid)` | an `IManagerForApplication` whose command 0 returns 124-200 for the unlinked user, which the SDK converts to false; an unknown user is 124-100 |
| 150 `IsUserAccountSwitchLocked` | 0: the control data's default (a `.nup` carries none) |

A null or short argument is 124-20.

### aoc:u

`IAddOnContentManager` (`aoc.c`): 50 `CheckAddOnContentMountStatus` (the process id sent): success. The SDK's
`nn::account::OpenUser` calls it first; it fails on the console when add-on content the process mounted has gone, and
this host installs none, so there is nothing to lose.

### System settings

`system_settings.c`: the console's system language, which the services answer from (appletOE 21). The `language` option
is a LanguageCode or `auto` (the default): the computer's user language (`GetUserDefaultLocaleName` on Windows,
`LANGUAGE`, `LC_ALL`, `LC_MESSAGES`, `LANG` on Linux, `plat_user_language`). A BCP 47 tag maps to the console's 18 codes
(their index is the `Language` value, switchbrew "Settings services"): the exact code first (`pt-BR`, `zh-TW`), then by
language and region (`en-US`/`en-CA` to `en-US`, other English to `en-GB`; `fr-CA`, other French `fr`; `es`/`es-ES`,
other Spanish `es-419`; `pt-BR`, other Portuguese `pt`; Chinese of Taiwan, Hong Kong, Macau or `Hant` to `zh-Hant`,
other Chinese `zh-Hans`; `ja`, `de`, `it`, `ko`, `nl`, `ru` by language). A language the console does not have is
American English (logged when the option named it). The boot logs the choice: `settings: system language pt-BR (option
auto, the computer's pt-BR)`.

#### The game's language

The game has 14 languages (its list at `NRO+0x1448B6C`, 1.1.1): `ja`, `en-US`, `fr-CA`, `es-419`, `en-GB`, `fr`, `de`,
`it`, `es`, `nl`, `zh-Hans`, `ko`, `zh-Hant`, `pt-BR`. It asks once, at its start (`NRO+0x11FCBC0`, `GetDesiredLanguage`),
compares the code with the list and keeps index 0, Japanese, when it finds none. A console never answers with such a
code: it chooses from the languages in the title's control data, which a `.nup` does not carry. Until 2026-12-30 this
host answered with the system language as it was, so `pt` (a PC in Portuguese of Portugal) and `ru` gave a game in
Japanese. Now `settings_title_language` gives the closest one the game has: `pt` is `pt-BR`, `zh-CN` is `zh-Hans`,
`zh-TW` is `zh-Hant`, `ru` is `en-US`, and the log says so (`settings: the game has no pt: it is told pt-BR`). The other
14 are themselves. `set` 0 (`GetLanguageCode`) still gives the system language. Test: `services-language`.

### Results

Each service's results are Horizon's, `(description << 9) | module` (`runtime/core/base/result.h`: `R_MODULE` and one
macro per module); each service file names its own descriptions, with the source (switchbrew "Error codes", or
Atmosphère's result headers for `fs` and `ro`, values only):

| Module | Service | Descriptions used |
|---|---|---|
| 1 | the kernel (also sessions and arguments) | `kernel.md#results` |
| 2 | `fsp-srv` | `fs.md#results` |
| 22 | `ldr:ro` | 3 AlreadyLoaded, 4 InvalidNro, 6 InvalidNrr, 7 TooManyNro, 9 NotAuthorized, 11 InvalidBssSize, 1025 InvalidAddress, 1026 InvalidSize, 1029 NotRegistered, 1030 InvalidSession (`ro_checks.h`) |
| 124 | `acc:u0` | 20 NullArgument, 100 UserNotFound |
| 128 | `appletOE` | 2 NoStorage, 502 storage already opened, 503 out of bounds |
| 129 | `prepo:u` | 1 a refused report (assumed: `#prepou`) |

### pctl

0 `CreateService` and 1 `CreateServiceWithoutInitialize` give an `IParentalControlService`; 1 `Initialize`. A console
with no parental controls set: nothing is restricted.

### prepo:u

`IPrepoService` (`prepo.c`): only 10105 `SaveReportWithUser`, the one command the game's code reaches (`nn::prepo::
PlayReport::Save`, called from 7 functions of the NRO). Its request: the user's Uid (16 bytes) and a reserved `u64`, the
client's process id, the event id in a pointer (X) buffer and the report in a map alias (A) buffer.

What the console does: it keeps the report locally and sends it to Nintendo later, when the player allows it and the
console is online. What this host does: the same checks, then the report is counted and dropped. Nothing is written to
disk and nothing leaves the process, whatever the options; an offline console never sends one either, so the game
cannot tell. The checks, all answered 129-1:

- the user must be the console's user (`account_is_user`);
- the event id buffer is 1 to 0x20 bytes and holds a string of 1 to 31 characters with its NUL;
- the report is 1 to 0x4000 bytes of guest memory. Its contents are the SDK's (a MessagePack map written by
  `PlayReport::Add`) and are not parsed: the host has no use for them.

A request without the process id is `R_INVALID_HANDLE` (the same as the other services that need it), one with
fewer than 0x18 bytes of arguments `R_INVALID_SIZE`. The log has one line per report with its event id and size.

Name: switchbrew (BCAT services, checked 2026-12-08) lists 10105 as `SaveReportWithUser` on firmware 10.0.0-20.5.0 and
`SaveReportWithUserOld3` from 21.0.0 (where 10107 takes the name); the request layout and the result codes are not on
that page and are not confirmed.

Assumptions (none measured on a console): the result 129-1 for every refused report (the SDK's own client uses
129-5 for a report with no buffer and 129-106 as "try again", so the module is right and the description is a guess);
that the console refuses an unknown user (it may accept it); the largest report, 0x4000 (switchbrew's figure, the
SDK's `BufferSizeMax` was not read); the event id buffer, 0x20. The other 23 commands of the interface have no caller
reachable from the game and stay unanswered: the first one sent stops the run naming it.

### csrng

`IRandomInterface` (`csrng.c`) 0 `GenerateRandomBytes` (switchbrew "SPL services": one output buffer, type 0xA). The
console fills it from its hardware generator; this host from the computer's CSPRNG through `plat_random`
(`BCryptGenRandom` on Windows, `getrandom` on Linux), in pieces of 0x1000 bytes. An empty buffer is success with
nothing written; a buffer that is not guest memory is `R_INVALID_ADDRESS` (an assumption: the kernel would refuse the
mapping). If the computer's generator fails the run stops naming it: weak random bytes are never handed out. The
SDK reaches it through `nn::crypto::GenerateCryptographicallyRandomBytes` and `std::random_device`.

### ectx:aw

`IWriterForApplication` 0 `CreateContextRegistrar` returns an `IContextRegistrar`; the registrar's 0 `Complete(u32
result, A buffer: the context)` (`ectx.c`; names from switchbrew "Glue services", which gives no layouts: the request
shapes are measured from the game's code). The console keeps the context to enrich the error report it shows and may
send. Here it is accepted and dropped; nothing is stored or sent, and no result other than success is given for any
input (the console's answer to a bad context is not documented). `IWriterForApplication` 1 `CommitContext` has no
caller reachable from the game and stays unanswered.

### set

`ISettingsServer` 0 `GetLanguageCode` (`set.c`; switchbrew "Settings services": no input, a `LanguageCode` out) gives
the system language (`IApplicationFunctions` 21 gives the closest one the game has, `#the-games-language`). The
other 12 commands have no caller reachable from the game.

### nsd:u

`IManager` (`nsd.c`; switchbrew "Sockets services") 11 `GetEnvironmentIdentifier`: the 8-byte string `lp1` (a retail
console's environment) in the output buffer, `R_INVALID_SIZE` for a buffer of another size. 21 `ResolveEx(Fqdn)`:
a 0x100-byte name in, the name out (0x100 bytes) with every `%` replaced by `lp1`, and a `u32` inner result 0. A
name without a NUL in its 0x100 bytes, or one that does not fit once expanded, is `R_INVALID_SIZE` (an assumption:
the console's code is not known here).

Differences: the console also maps names through the settings it keeps for the environment (a file of its own that
this host does not have), so a name without `%` comes back as it was. Nothing is looked up on any network: the
resolution of the real address is the socket layer's, not this service's. The other 27 commands have no caller
reachable from the game.

### time:u

`IStaticService` 3 `GetTimeZoneService` and 20 `GetSharedMemoryNativeHandle` (a copy handle to the time shared
memory, below). The SDK reads its clocks from that memory, not through commands. Also 0 `GetStandardUserSystemClock`
and 1 `GetStandardNetworkSystemClock` (each an `ISystemClock`) and 200
`IsStandardNetworkSystemClockAccuracySufficient`; see "The network clock".

`ITimeZoneService` (phase 5a3) 101 `ToCalendarTimeWithMyRule(s64 POSIX time)`: 0x20 bytes out, a `CalendarTime`
`{s16 year, s8 month 1-12, day, hour, minute, second, pad}` then a `CalendarAdditionalInfo` `{u32 day of the week
0-6 from Sunday, u32 day of the year 0-365, char zone[8], u32 daylight saving, s32 offset from UTC in seconds}`
(switchbrew's layouts; `_Static_assert`ed). "My rule" is the device's time zone: the PC's, through the platform's
local time (`plat_local_time`: `localtime_r` and `tm_gmtoff`/`tm_zone` on Linux; `_localtime64_s` and the offset from
`_mkgmtime64` on Windows). Windows gives no abbreviation, so the zone name there is the offset written as `+03` or
`+0530` (an assumption: the console names it from its time zone rule, `-03` for São Paulo; a console trace would give
the exact text). A time the PC cannot convert stops the run naming it. The game asks it at the tutorial, the first
time 2026-12-07 06:18:58, `-03`, UTC-10800 s in the measured run.

### The network clock

A console that has never reached a time server (or has no internet connection) has a network system clock that was
never set. This host answers for that console, whatever the computer's connection: the network clock's context in the
shared memory is all zero, so its source id is not the steady clock's and the SDK takes the clock as unset;
`ISystemClock` 0 `GetCurrentTime` on it is 116-103 (`UninitializedClock`, switchbrew "Error codes"), 2
`GetSystemClockContext` is the zero context, and `IStaticService` 200
`IsStandardNetworkSystemClockAccuracySufficient` is false. The user clock (`GetStandardUserSystemClock`) is the
computer's wall clock: 0 gives its POSIX time, 2 its context. A game that needs network time asks the time server
through `ntc`, which answers that no network time is available (`network.md#network-clock`). Unconfirmed against a console: that 116-103 is
the very result of an unset network clock (switchbrew names the code, not the situation), and the order of the two
checks in the SDK's own reader.

`ITimeZoneService` 0 `GetDeviceLocationName` returns 36 bytes with the PC's IANA name. Windows uses its ICU
mapping and Linux uses TZ or the zoneinfo symlink. The fallback is Etc/UTC. Commands 3, 6 and 201 remain open.

### The time shared memory

0x1000 bytes, read only to the game, mapped once on the boot. The layout is the one this SDK's own reader reads
(measured on the lifted `nn::time::detail::SharedMemoryClient`; the Switch 2 layout differs from switchbrew's): each
entry is a u32 generation counter followed by two copies (the reader takes copy `counter & 1` and retries when the
counter moved):

| Offset | Entry | Value written |
|---|---|---|
| `0x38` | user system clock context (copies at +8, 0x20 bytes each: offset, steady time point) | the host's UTC seconds as the offset over the steady clock |
| `0x80` | network system clock context | the same as the user clock |
| `0xC8` | automatic correction (bool at +4) | 1 |
| `0xD0` | steady clock (copies at +8, 0x38 bytes each: base, rate, shift, offset, limit, source id) | rate 0, offset 0, limit 0: seconds of the system tick |

`[0, 0x38)` is not read by this SDK and stays zero. The steady clock's source id is a random UUID made at start; the
clock contexts carry the same id, so the SDK treats them as valid.

### fsp-srv

`IFileSystemProxy` 1 `SetCurrentProcess`, 1005 `GetGlobalAccessLogMode` (0: no access log), 200
`OpenDataStorageByCurrentProcess`: an `IStorage` over the game's RomFS (`fs.md#the-romfs-image`), with 0
`Read(offset, size)` into a B buffer and 4 `GetSize`. 51 `OpenSaveDataFileSystem(space, SaveDataAttribute)`: an
`IFileSystem` over the save (`fs.md#save-file-systems`, `saves.md`). The attribute (0x40 bytes after the u8 space id
and padding to 8): program id (0: the caller's), user id, system save id, type (1 Account), rank, index. Space User (1)
only, else InvalidSaveDataSpaceId; an Account save of this program, rank 0, index 0 only, anything else a fatal error
naming it (not reached); an unknown user is TargetNotFound; a save already mounted, TargetLocked. A read, a write or
the save's opening reach the host's files outside the kernel lock with the thread's virtual core given up
(`kern_core_leave`), as file I/O blocks a client on the console.

(Phase 5a3.) Every `fsp-srv` session answers `QueryPointerBufferSize` with 0x800. The SDK's fs client sends each path
as a pointer (X) buffer of 0x301 bytes and refuses a request whose X buffers, each rounded up to 16 bytes, do not fit
the session's pointer buffer (2011-0141, `sdk+0xc7038`); with 0 the game's first path request, `OpenFile` on its save
at the title screen, aborted. RenameFile's two paths need 0x620. The console's size was not measured: 0x800 is the
smallest power of two that holds every request this SDK sends (an assumption; the console's answer would verify it).
With `trace-ipc` on, each RomFS read is logged with its offset and size (`fsp-srv: RomFS read <offset>+<size>`), which
`tools/survey/cra.py reads` turns into the files of `42` read.

### ldr:ro

4 `RegisterProcessHandle`, 2 `RegisterModuleInfo`, 0 `MapManualLoadModuleMemory`: the checks of the console's `ro`
(`ro_checks.c`: the NRR of either version, the NRO's header and segments, the hash in a registered NRR, the module
id not loaded twice; Atmosphère's ro as the description of the behaviour, `docs/research/atmosphere-ro.md`), then the
NRO capture (`nro-capture.md#the-capture`) in a build without the NRO, or the mapping of the lifted NRO into its slot
(`nro-module.md#mapping`).

### hid

The controllers' service, its shared memory and the controller plugged into it: `input.md` (`runtime/sdk/services/
hid.c`). Its session reports a pointer buffer of 0x1000 bytes (`input.md#known-problems`).

### friend:u

`IServiceCreator` (`friends.c`): 0 `CreateFriendService` returns an `nn::friends::detail::ipc::IFriendService`. The
boot reaches it from `nn::friends::Initialize` and sends no command to the friend service yet; its first command will
stop the run naming it. Talking to Nintendo's online services is not a goal (`ARCHITECTURE.md` section 1).

### nfp:user

The amiibo service (`nfp.c`): `IUserManager` 0 `CreateUserInterface` returns an `nn::nfp::detail::IUser`. The runtime
answers as a console that has NFC switched on and a reader in each controller that has one. What is held to a reader
comes from the tag source (`amiibo.md#the-tag-source`): by default **no amiibo**, so the device states are only
Initialized and SearchingForTag and every tag command answers 2115-0073; with a virtual amiibo presented the same code
goes through TagFound, TagMounted and TagRemoved and answers the structures (`amiibo.md`, self-test `services-nfp-tag`).

The measured use (2026-12-07, `avx2`, `--gpu null`, this change): confirming Free Play's rules makes the game send,
in this order, `GetServiceHandle "nfp:user"` (caller `nro0+0x91be50`), 0 `CreateUserInterface`, 0 `InitializeNfp`,
23 `AttachAvailabilityChangeEvent`, then about 4 s later 19 `GetState` and 1 `FinalizeNfp`. It sends no
`ListDevices` and starts no detection on that screen.

| Command (IUser) | Answer | Source |
|---|---|---|
| 0 `InitializeNfp(pid, u64 aruid, u64 0, buffer)`, 300 `InitializeWithExtendedApplicationArea` | success; needs the process id (`R_INVALID_HANDLE`, as the other services); the library is Initialized and every device Initialized | switchbrew "NFC services"; the SDK's client (`nn::nfp::Initialize`, sdk+0x4fd5e0, vtable slot 4, aborts on failure) |
| 1 `FinalizeNfp` | success; every device back to Initialized | the SDK's client (sdk+0x4fd690) |
| 2 `ListDevices(C buffer DeviceHandle[]) -> s32` | the controllers with a reader (No1..No8, then Handheld; FullKey, Handheld, JoyDual and JoyRight have one, JoyLeft alone has none), at most the buffer's size; none: 2115-0064 (the SDK's own answer when it finds no device, sdk+0x4fe3e0 passes the result on) | switchbrew; assumption for the no-controller case |
| 3 `StartDetection(handle)` | Initialized or TagRemoved: success, now SearchingForTag; otherwise 2115-0073 | switchbrew's state values (the SDK's retry, sdk+0x4fe420, looks at 2115-0114 only) |
| 4 `StopDetection(handle)` | success, Initialized (also from Initialized) | |
| 5 `Mount(handle, u32 ModelType, u32 MountTarget)`, 6 `Unmount`, 7 `OpenApplicationArea`, 8 `GetApplicationArea`, 9 `SetApplicationArea`, 10 `Flush`, 12 `CreateApplicationArea`, 13 `GetTagInfo`, 14 `GetRegisterInfo`, 15 `GetCommonInfo`, 16 `GetModelInfo`, 24 `RecreateApplicationArea` | with no tag: 2115-0073 (wrong device state). With a virtual amiibo: the states and results of `amiibo.md#the-tag-source`; layouts of TagInfo (0x58), ModelInfo, CommonInfo, RegisterInfo from switchbrew, ModelInfo's field order from nxnative | switchbrew; the 0073 for the commands that read a tag's data is an assumption |
| 11 `Restore`, 301..303 the extended application area | with no tag: 2115-0073; on a mounted tag the run stops naming the command (the console's answer is not known) | |
| 17 `AttachActivateEvent(handle)`, 18 `AttachDeactivateEvent(handle)`, 23 `AttachAvailabilityChangeEvent` | a copy handle of an event that is never signalled | switchbrew |
| 19 `GetState` | 0 NonInitialized, 1 Initialized (0 before `InitializeNfp`) | the SDK aborts when it fails (sdk+0x4fd7a8) |
| 20 `GetDeviceState(handle)` | 0 Initialized, 1 SearchingForTag; 5 Unavailable for a handle that names no connected controller | switchbrew; Unavailable for an unknown handle is an assumption (the SDK aborts on a failure, sdk+0x4fd83c) |
| 21 `GetNpadId(handle)`, 22 `GetApplicationAreaSize(handle)` | the npad id; 0xd8 | switchbrew |

A `DeviceHandle` is eight bytes the SDK passes back unchanged; here its low word is `0x4e460000 | npad id` and the high
word zero (the SDK does not look inside). A device whose controller goes away forgets its state, so a handle that names
it answers 2115-0064 (Unavailable for `GetDeviceState`). A command that reaches the service before `InitializeNfp`
stops the run naming it (exit 79): the SDK never sends one, and the console's answer is not known. The commands of
`nfp:sys` and `nfp:debug` (25 and up) are not served here, and the game does not open those services.

Result module 115: 64 DeviceNotFound, 73 WrongDeviceState. State values: switchbrew's (0 Initialized, 1 SearchingForTag,
2 TagFound, 3 TagRemoved, 4 TagMounted, 5 Unavailable). The lock order is the service's state, then hid's npad lock
(`input.md`); hid never calls into nfp.

### aud:u, auddmg:u

(Phase 5a2.) The audio services: `aud:u` hands out the SDK's own renderer server objects, each command forwarded to
them; `auddmg:u` answers the server's device question. `audio.md#audu`, `audio.md#auddmgu`.

### pl:u

(Phase 5a2.) The built-in fonts: 2000 the shared memory, 2010 `GetBuiltInFontData`, served with the project's own font set (decision 0011). `fonts.md`.

### nifm:u, ntc, bsd:u, sfdnsres, ssl

[Network services](network.md) includes the `ldn:u` and `ngc:u` interfaces and the local-only LAN request.

### The error viewer

Applet 0xe or 0x0100000e, `applet_error.c`. It reads the startup result and shows it over the game until A or B. Three
results are about what this program does not have, and get a title and a text in the player's language instead of a code:

| Result | When | Text |
|---|---|---|
| 110-300, no LAN request refused | an online mode was picked | the online modes need Nintendo's servers; what works between PCs |
| 110-300, LAN Play's request refused | no usable address | check the connection, `lan-ip` and `lan-peer` |
| 287-1 | GameShare was picked | [GameShare](#gameshare) |

Any other result shows its code (2110-0300 and the like). Custom text and recovery actions of the console's viewer are
outside this one.

### GameShare

`nn::streamplay` sends a guest's picture to a console nearby, through a second display service, the video encoder and the
radio (`stpl:u`): none exists here. The SDK's own code stopped the run at the first of them. Five of its functions are
answered by name instead (`ov_streamplay.c`): the guest displays and windows are handles the game only passes back,
`GetRequiredMemorySize` asks one page, and `Initialize` answers 287-1. From there the game's own path for a failure
runs: it frees the memory, closes GameShare, opens the error viewer and goes back to the main menu (seen on 2026-12-30, as was the text for the online modes). The question comes only after the GameShare menus, when the match type is chosen. 287-1 is this program's
number, not a console's. The other 18 functions are not reached without `Initialize`, and one that is still ends the run
naming it.

### Services not implemented yet

`sm` hands out sessions only for the services above. A service the console has and this host does not implement yet
ends the run (exit 79) with its name and the guest caller's frames; one the game's NPDM does not allow is answered
NotAllowed, as the console does. Since phase 5a2 the boot does not stop at a service: it stops in the movie decoder
(`docs/dev/game/boot.md#the-stop`).

## What the console does

Each service is a process with its own sessions; `sm` checks access against the NPDM; the kernel copies messages
between the client's TLS and the server's buffers; domains multiplex objects over one session.

## What we do the same and where we differ

| Subject | Same | Different, and why |
|---|---|---|
| Message formats, control requests, domains, results | yes | |
| sm access check | the NPDM's list | |
| Where a service runs | | on the client's host thread (no server process); the client gives its core up meanwhile (`ipc-yield`) |
| QueryPointerBufferSize | | 0 for most services here, 0x1000 for `hid`, 0x800 for `fsp-srv` (its paths travel in X buffers): the console's sizes are per service and not measured |
| Time zone | the PC's | the zone's name on Windows is the offset (`+03`), not an abbreviation |
| appletOE state | in focus, docked, the launch messages | commands 320/321 answered enabled, DisplayVersion the generated version, the languages read from the game's own list (the console reads the control data) |
| Users | one user, preselected at launch | made by the host at the first run, nickname "Player" (the person makes them on a console) |
| Library applets | the SDK's requests, the out-of-focus state while one is in front, the answers' layouts | the applet is a host thread and our own screen, not a program of the system; only the controller applet exists (`#library-applets`) |
| time | the SDK's own layout | the steady clock counts from the process start; the network clock was never set (no network time, `#the-network-clock`) |
| Shared memory views | | a copy per view (`kernel.md#shared-memory`) |

Measured on the boot to the stop (`boot.md`; Intel Core i9-11900K, Windows 11 Pro 26200, `avx2`, 2026-12-07, tree
not committed): 9 services opened through `sm` (12 `GetServiceHandle` calls), 65 distinct commands (control requests
and domain closes included):

| Service / interface | Commands reached (id name) |
|---|---|
| `sm:` | 0 RegisterClient, 1 GetServiceHandle |
| (control) | 0 ConvertCurrentObjectToDomain, 2 CloneCurrentObject, 3 QueryPointerBufferSize |
| `lm` | 0 OpenLogger |
| `appletOE` | 10 OpenApplicationProxy2 |
| `IApplicationProxy` | 0, 1, 2, 3, 4, 11, 20, 40, 60, 1000 |
| `ICommonStateGetter` | 0 GetEventHandle, 1 ReceiveMessage, 5 GetOperationMode, 6 GetPerformanceMode, 9 GetCurrentFocusState, 66 SetCpuBoostMode (twice), 900 SetRequestExitToLibraryAppletAtExecuteNextProgramEnabled |
| `ISelfController` | 11 SetOperationModeChangedNotification, 12 SetPerformanceModeChangedNotification, 13 SetFocusHandlingMode, 16 SetOutOfFocusSuspendingEnabled, 91 GetAccumulatedSuspendedTickChangedEvent, 2400 SetRtcScreenSharingAudioEnabled; **2000 not implemented (the stop)** |
| `IWindowController` | 1 GetAppletResourceUserId, 10 AcquireForegroundRights |
| `IApplicationFunctions` | 1 PopLaunchParameter, 21 GetDesiredLanguage, 23 GetDisplayVersion, 130 GetGpuErrorDetectedSystemEvent, 210, 320, 321 |
| `IGraphicsScalingParametersFunctions` | 10 GetGraphicsScalingParameters, 1050 SetGraphicsScaleChangedNotificationEnabled |
| `IStorage` / `IStorageAccessor` (applet) | 0 Open (twice) / 0 GetSize, 11 Read, domain closes |
| `nfp:user` / `IUserManager`, `IUser` | 0 CreateUserInterface / 0 InitializeNfp, 23 AttachAvailabilityChangeEvent, 19 GetState, 1 FinalizeNfp |
| `pctl` / `IParentalControlService` | 1 CreateServiceWithoutInitialize / 1 Initialize |
| `time:u` | 3 GetTimeZoneService, 20 GetSharedMemoryNativeHandle |
| `fsp-srv` | 1 SetCurrentProcess, 1005 GetGlobalAccessLogMode, 200 OpenDataStorageByCurrentProcess (twice), 51 OpenSaveDataFileSystem |
| `IStorage` (RomFS) | 0 Read (8), 4 GetSize, domain close |
| `ldr:ro` | 4 RegisterProcessHandle, 2 RegisterModuleInfo, 0 MapManualLoadModuleMemory |
| `acc:u0` | 160 InitializeApplicationInfoV2, 150 IsUserAccountSwitchLocked, 101 GetBaasAccountManagerForApplication |
| `aoc:u` | 50 CheckAddOnContentMountStatus |

`ectx:aw` is opened and receives no command before the stop. No `IFileSystem` command is reached: the save is mounted
and the stop comes next.

## Options

`trace-ipc` (every request), `ipc-yield`, `language`, `save-dir` (`build.md#options`).

## How to test it

`build/bin/avx2/mtf-recomp-selftest.exe --selftest=NAME` (the gate runs them), `runtime/tests/
test_ipc.c`:

| Test | Checks |
|---|---|
| `ipc` | a test service registered with sm: TIPC to `sm:`, CMIF requests and replies, domains, CloneCurrentObject on a domain session (a move handle; requests to the domain's objects through the clone; the domain outlives the clone), QueryPointerBufferSize, copy handles, SendSyncRequestWithUserBuffer and its errors |
| `ipc-time` | `time:u` through sm: the shared memory's handle and mapping, the user clock's offset is a plausible date, the user and network contexts carry the steady clock's id, automatic correction set |
| `ipc-pctl` | `pctl` through sm: CreateService and Initialize |
| `services-account` (`test_services.c`) | `acc:u0` through sm: InitializeApplicationInfoV2 without and with the process id, the user count, existence, ListAllUsers with a zero tail, GetProfile and IProfile 0/1 (the nickname "Player"), an unknown user, GetBaasAccountManagerForApplication, IsUserAccountSwitchLocked; the same user read back from `profile.bin` |
| `services-aoc` | `aoc:u` 50 with and without the process id |
| `services-applet-storage` | one accessor at a time (502), GetSize, Write and Read inside and past the end (503) |
| `applet-library` (`test_applet.c`) | the creator and an accessor over a domain session: CreateStorage of a negative size, PopOutData before anything (128-2), PushInData of an object that is not a storage, accessor 90 without its 0x20 bytes, an accessor closed with a storage pushed and never started |
| `applet-controller` (`test_applet.c`) | the controller applet as the SDK drives it (domain messages, the three storages, 90, Start, the state event, GetResult, PopOutData and Read) with controllers the test holds: A held at the start not counted, the game's buttons held while it runs, focus 2 (3 with the menu, 1 after), the view (counts, colours, texts), A confirming 2 of 2..4 players; 2 of 3 required: A refused, B cancels (2); take over off: both disconnected, a joining press not counted, A then confirms with one player and the other stays out; single mode (1 player, the other left out); the strap guide closed with B (0). The messages start where the SDK's front would send them: what the front reads before them (the hold type in hid's shared memory, `input.md#the-shared-memory`) is checked by `input-hid-service` and seen only in a game run (`../../tested/README.md#the-controller-applet`) |
| `services-application` | PopLaunchParameter: UserChannel empty, PreselectedUser once with the user's id; GetDesiredLanguage `fr-CA` (the self-tests' language); operation and performance modes, their notifications, 210's event, the graphics scale `{10, 0, 0}`, GetDisplayVersion; (phase 5a2) the default display resolution and its event, LockExit and UnlockExit (plano-10: the close request with the exit not locked, locked and timing out, message 4 received, the wait ended by an UnlockExit from another thread), the message queue at launch (15, 1, then 128-3, the event cleared), the focus, SetCpuBoostMode, the window controller (the process id, foreground rights), the stored settings, 91's and 130's events never signalled, ISelfController 9's event signalled (twice, not cleared by the wait), 320 and 321, every proxy getter |
| `services-boot` | (phase 5a2) `lm` OpenLogger and SetDestination, `appletOE` 10 with and without the process handle, `time:u` 3 |
| `services-pl` | (phase 5a2) `pl:u` 2000 and 2010 (`fonts.md#how-to-test-it`) |
| `audio-*` (`test_audio.c`) | (phase 5a2) `aud:u`, `auddmg:u`, the ADSP, the sinks, transfer memory (`audio.md#self-tests`) |
| `services-nfp` (`test_nfp.c`) | `nfp:user` through its manager: GetState before and after InitializeNfp, the process id, ListDevices with no controller, with a Pro Controller, a handheld, a left and a right Joy-Con, and a buffer for one handle; StartDetection, GetDeviceState, a second StartDetection, StopDetection, a controller that goes away; every command that needs a tag; the three events never signalled; FinalizeNfp; command 300 |
| `services-prepo` (`test_system.c`) | `prepo:u` 10105: a valid report and the largest, one byte too many, an empty report, event ids of 0, 0x21 bytes, without a NUL and empty, an unknown and a zero user, no event id buffer, no process id, short arguments, a report that is not guest memory; only the two valid ones are counted |
| `services-csrng` (`test_system.c`) | `csrng` 0: two buffers of 0x3000 bytes differ and are not mostly zero, nothing past the size is written, an empty buffer, an odd size, an address that is not guest memory |
| `services-ectx` (`test_system.c`) | `ectx:aw` 0 returns a registrar; `Complete` with a context of 0x1800 bytes, with an empty one and with no buffer |
| `services-nsd` (`test_system.c`) | `nsd:u` 11 and its wrong size; 21 with `%`, with several, with none, an empty name, no NUL, an expansion past 0x100, wrong buffer sizes |
| `services-time-clocks` (`test_system.c`) | `time:u` 200 false; the user clock gives the wall clock and a context, the network clock 116-103 and a zero context |
| `services-application` (`test_services.c`) | also `appletOE` 50 (stable, version 4), 190 (two times, short request) and `set` 0 equal to command 21 |
| `services-language` | tags to codes: exact codes, regions, Chinese scripts, unknown languages |
| `saves-fsp-srv` (`test_saves.c`) | `fsp-srv` 51 and the save's file system (`saves.md#how-to-test-it`) |
| `ro-checks`, `ro-session`, `ro-map-code` (`test_ro.c`) | `ldr:ro`'s checks, the command order, the code mapping (`nro-module.md#how-to-test-it`) |
| `input-hid-service` (`test_input.c`) | every `hid` command, `IAppletResource` 0, `IActiveVibrationDeviceList` 0 (`input.md#how-to-test-it`); `friend:u` 0 and the interface it returns |

## Known problems

- QueryPointerBufferSize answers 0 everywhere but `hid` (0x1000) and `fsp-srv` (0x800); none is measured on a
  console.
- Commands 320 and 321 are answered enabled without the title's control data.
- The steady clock counts from the process start, and the network clock is never set.
- `IManagerForApplication` implements only the availability check. `ITimeZoneService` implements 0 and 101.
  `GetProgramTotalActiveTime` remains open.
- On Windows the time zone's name is the UTC offset (`+03`), not the console's abbreviation.
- `nfp:user`: assumptions are the answer of ListDevices with no controller (2115-0064), the wrong-state result for the commands that read a tag, and Unavailable for a handle that names no device; none is measured on a console.
- Assumption: the game is launched with a preselected user (it opens its user only with `TryOpenPreselectedUser`).
- Assumption: the user account switch is unlocked (the control data's default; the `.nup` has none).
- Assumption: the display version is the version name the build was generated for (no control data).
- Assumption: the graphics scaling parameters' words 2 and 3 are zero (their meaning is not known; no SDK function
  the game imports reads them).
- Assumption: the user's nickname is "Player" and its UserData (icon) is zero.
- Only the controller applet exists; another library applet (the game imports `nn::err::ShowError` and
  `nn::swkbd::ShowKeyboard`) stops the run naming its AppletId (`#library-applets`).
- Controller applet assumptions (`#the-controller-applet`; not read in the console's applet, not measured): B cancels
  and A confirms (no time-out, no closing by itself once enough players are in); left justify and permit dual (bytes 3
  and 4 of the argument) are not read, as this host's screen and hid do not tell their cases apart; counts out of
  range are clamped; the selected npad is the lowest player's; a player left out past the maximum stays out until its
  controller reconnects or the next applet (on the console it is disconnected and comes back at a press), and with a
  maximum of one its buttons feed player 1 (`input.md#players`); the launchable event is always signalled.
- `ISelfController` 2000 GetGraphicsSupervisor is no longer reached: `nv::InitializeGraphics` is an SDK override
  (`vi.md#the-graphics-system`). The boot's stop is `aud:u` (`boot.md`).

## Code files

`runtime/sdk/ipc/ipc.c`, `ipc.h`; `runtime/sdk/services/` (`services.c` the registry, `sm.c`, `lm.c`, `applet.c`,
`applet_storage.c`, `applet_library.c/.h`, `applet_controller.c/.h`, `account.c`, `account_store.c`, `aoc.c`, `system_settings.c`, `pctl.c`, `prepo.c`, `csrng.c`, `ectx.c`, `set.c`, `nsd.c`, `time.c`, `fsp_srv.c`,
`fsp_fs.c`, `ldr_ro.c`, `ro_checks.c/.h`, `hid.c`, `friends.c`, `nfp.c`, `nifm.c`, `ntc.c`, `bsd*.c`, `sfdnsres.c`, `ssl*.c`, `services.h`), `runtime/nfc/`; `runtime/core/base/result.h`; `runtime/core/kernel/kern_ipc.c`;
`runtime/tests/test_ipc.c`, `test_services.c`, `test_applet.c`, `test_saves.c`, `test_ro.c`, `test_input.c`, `test_nfp.c`,
`test_system.c`, `test_network.c`.
