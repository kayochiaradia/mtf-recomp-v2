# The system surface (what the game can ask of the console)

## What it is

The list of everything the game can ask of the system, found by reading its code instead of by running it until it
stops: every service name it can ask `sm` for, every command the SDK's client code can send on each interface behind
those services, which of them the game's own imports lead to, every SVC, and for each one what this host does today.

It exists because a service the host lacks ends a run with exit 79 the first time the game opens it
(`services.md#services-not-implemented-yet`), and finding them one stop at a time costs a play session each. The list
is `docs/system-surface.tsv` (versioned: interface names and command ids are linkage facts of the SDK, as the symbol
names of `docs/coverage.tsv` are); the tools are `tools/survey/surface.py` and its three helpers; the longer outputs,
which name the game's functions, stay under `build/survey/surface/`.

## How it works

### How the surface is recovered

The game is three modules: `main`, `sdk` and one NRO. Only `sdk` holds SVC instructions (57 sites, one small wrapper
function per SVC number) and only `sdk` holds service clients. `main` and the NRO reach the system through the names
they import, and all but 17 of those 1,337 names are code or data of `sdk` or `main` (the 17: eight `glslc*`, six
`ZSTD_trace_*`, two thread-local initialisers of a library the game links, and `Abort_`; none is a system call). So
the surface is read from `sdk`, and the game's part of it is what its imports lead to.

1. **Service names.** The NPDM's service access list (ACI0) is the upper bound: 46 names for this game. A name counts
   as having a client when a function of `sdk` takes the address of that string (directly or in a table of names, as
   `pctl`'s four are) and, for a name the NPDM does not list, when that function is within three calls of
   `nn::sm::GetServiceHandle`. 42 of the 46 have one; `apm`, `banana`, `mnpp:app` and `nfc:mf:u` have none in this
   SDK. `sdk` builds no service name at run time: the only caller of `GetServiceHandle` besides `sm`'s own manager
   start is `nn::sf::hipc::ConnectToHipcService`, called from 83 functions, each of which takes its names as strings.
2. **Interfaces.** A client object is a C++ proxy whose class name holds `CmifProxy<Interface, ...>`. Every such class
   is found from its RTTI name (265 classes of 248 interfaces; several classes of one interface differ in allocator or
   session kind and are merged), and its vtable from the type information.
3. **Commands.** Vtable slots 0 to 3 are the object's own; each later slot is one command. Most are a three-instruction
   thunk that loads the command id and branches to a request builder shared by every command with the same argument
   layout: the id is read from the constant (`constant_before`). The rest (the commands that return an object, or
   size their buffers first) are run in Unicorn up to their `svcSendSyncRequest` and the id read from the message.
   3,944 commands are resolved this way; 77 slots reach no request (most are a placeholder that aborts).
4. **Children.** The interfaces whose vtables a command's code (three calls deep) takes are what that command returns.
   A service leads to its root interface (the proxy made near the function that takes the name) and, through these
   commands, to the rest.
5. **SVCs.** The wrapper functions, by the number in their `svc` instruction.
6. **The game's part.** A walk over `sdk` from every name the game imports (and `sdk`'s own start-up functions):
   direct calls, calls through `sdk`'s PLT, every function whose address is taken, every function in a pointer
   table whose address is taken. It does not enter a function the runtime overrides (`loader.md#sdk-overrides`):
   the display, GPU and video-codec clients sit behind overrides and are never reached on this host. The names
   `sdk` imports back from `main` (the allocator family) are followed into `main` and out again.

### Request shapes

Each request builder is run twice in Unicorn with every argument pointing at its own zeroed region, a session object
whose methods return a handle, and a pointer-buffer size large enough for any layout. The message it leaves in the
thread's buffer gives the shape: HIPC type, bytes of raw arguments, the number of X/A/B/W/C buffers, copied and moved
handles, whether the process id is sent, whether the session is a domain and how many objects go in, whether the
request goes out with a user buffer. Two runs with different argument values tell an id that is the builder's own
from one passed in. 1,149 of the 1,461 functions that send a request get a shape this way. The `request` column of
the table writes it as, for example, `type 6, in 0x8, X1, C2, 1 copy, pid, domain`. The size of the reply is not
recovered (it is the server's to write).

### Which commands the game can send

A call through a proxy's vtable is not an edge the walk can follow: the code loads the vtable from an object, and
which interface that object is cannot be read locally. So the `game` column is an estimate with four values:

| `game` | Meaning |
|---|---|
| `yes` | A name the game imports leads, staying inside its own SDK library, to a virtual call at this command's slot, and the interface is one a called command returns (or a service's root). |
| `indirect` | No import does, but some reached function of a library that uses this interface's namespace calls that slot (another library's start-up, a callback). |
| `open` | The game's imports open a service that leads to the interface, and no caller of this command was found. |
| `no` | No reached code opens a service that leads to the interface. |

`yes` is an upper bound, not a proof: the same slot number exists on every interface of a namespace, so a call at
slot 4 of one marks slot 4 of the others. `no` is the firm one: the game imports nothing of that library and no
reached code takes the service's name (`bcat:u`, `mii:u`, `nfc:user`, `caps:u`, `irs`, `chat:u`, `nim:eca`, ...).
Which libraries use which namespace when the names differ (`nn::oe` for `nn::am::service`, `nn::fs` for `nn::fssrv`)
is the small `CLIENTS` table in `surface.py`.

### What the runtime answers

Read from this tree, with no game copy: the services `ipc_service_register` names, every `IpcCommand` table bound
to an `IpcInterface`, and the `ipc` rows of `docs/coverage.tsv`. The `host` column is

| `host` | Meaning |
|---|---|
| `tested` | The command is answered and its coverage row names a test. |
| `answered` | It is in a command table and no tested coverage row says so. |
| `missing: no command` | The service is registered, the command is not: the run stops there with exit 79. |
| `missing: no service` | No service of the row is registered: the run stops when the game opens it, exit 79. |

The runtime labels some interfaces with shorter namespaces than the SDK's (`nn::aoc::IAddOnContentManager` for
`nn::aocsrv::detail::IAddOnContentManager`); a label whose last component names exactly one interface of the table
is that interface. The gate runs this part alone (`--check-host`), so a service written or removed shows in the
table in the same commit.

### Dynamic evidence

Every run prints at its end the commands and SVCs it reached (`kernel.md#boot-report`). The survey reads those lines
from every log under `build/logs` (`ipc report:`, `svc report:`, and the `ipc: first` lines of a run that was killed
before its report) and writes, per command, how often the busiest run reached it and one log that did. It is the
check of the static part: every command a run reached must be in the table, and its `game` value says whether the
walk had found a caller.

### Coverage rows proved lifted

`surface.py --prove-lifted` turns an `import` row of `docs/coverage.tsv` from `todo` to `lifted` when all of this
holds: the name is a function `sdk` or `main` defines (the loader binds it to that module's lifted code); no override
replaces it and its row is not a trap; nothing the walk reaches from it writes a request; every SVC it can reach has
a `kernel` row; nothing it can reach is a virtual call made by a library that holds service proxies; the name is
not of such a library itself; and it is not an `nvn*` name (the host is the NVN2 driver, decision 0007). The two
about proxies are there because of the blind spot below: a function of a client library could send a command the
walk does not see, so those rows stay `todo` for a person. The row's test is the lifter's differential test, as on
the rows written by hand; its note says what the function was found to reach.

The rows that stay for a person can be settled by a run with `--fnprof 1`: a name whose address is in `<log>-calls.tsv`
was entered, and a command the host does not answer ends the run with exit 79, so a run that reaches its end answered what
those calls asked. On 2026-12-30 three routes (`tournament-vk` with the match played on, `adventure-story-vk`,
`local-play-host-vk`) settled 165 rows that way, and 29 names of data, which have no code to translate, became `lifted`
too. 502 rows are `todo`: 114 are traps or calls without a handler, which end the run by name; 388 no run has reached,
16 of them names no module defines.

### Blind spots

- **Virtual calls.** Which command a virtual call sends is matched by slot number and library, not by type. `yes`
  over-counts; a caller in an unexpected library is missed (one case in 106: `ISelfController` 2000, called by the
  graphics start-up that the overrides replace).
- **Senders outside the proxies.** 381 functions send a request without being a proxy method: the TIPC clients
  (`sm:`, the graphics supervisor, the video codec), control requests, hand-written messages (`capsrv`). 112 are
  within the walk's reach and for 111 of them no message was recovered; 67 belong to the display and GPU libraries
  whose public functions are overridden. They are listed in `build/survey/surface/senders.tsv`.
- **Code the game brings.** `main` and the NRO link their own network libraries (Pia, NPLN), which use the system
  only through the SDK names they import (`nn::socket`, `nn::ssl`, `nn::account`, ...), so they add no service; what
  they do with a socket once it is open is not in this list.
- **Names by string.** Nothing here follows a symbol looked up by name at run time (`nn::ro::LookupSymbol`).
- **Replies.** Only requests are read. What the console answers comes from elsewhere (switchbrew, the firmware
  catalogue of the recompilation notes, measurements on a console).
- **Order.** The list says what can be asked, not when. The order a player meets them in is an inference.

### How to regenerate

```
uv run python tools/survey/surface.py --write            # with a game copy: everything, about a minute
uv run python tools/survey/surface.py --check            # the same run, failing if the table would change
uv run python tools/survey/surface.py --refresh-host     # no game: only the name and host columns
uv run python tools/survey/surface.py --check-host       # no game: what the gate runs
uv run python tools/survey/surface.py --prove-lifted     # with a game copy: update docs/coverage.tsv
```

`--game` names the game copy (default `build/game/1.1.1`), `--logs` one or more folders of run logs, `--out` the
folder of the long outputs:

| File under `build/survey/surface/` | One row per |
|---|---|
| `services.tsv` | service name the SDK can ask for: allowed by the NPDM, opened by reached code, the host's state, its root interfaces, the SDK functions that take the name, the imports that lead to them |
| `commands.tsv` | command of the table, with how often runs reached it, a log that did, and the imports that lead to it |
| `svc.tsv` | SVC wrapper: within reach, the kernel's state, how often runs reached it |
| `imports.tsv` | imported name: who defines it, its library, overridden or not, the SVCs it can reach, whether it can reach a request |
| `senders.tsv` | function that sends a request outside the proxies |

## What the console does

The console answers every one of these services. The game's NPDM lets it open 46 names; the SDK it ships (20.5.17)
holds clients for 42 of them. On a console with no network, no amiibo and no second console nearby, the services are
still there and answer: an online check reports no connection, a scan finds nothing. That offline answer is what a
host without Nintendo's servers should give, service by service.

## What we do the same and where we differ

For the current host status use [the live table](../../system-surface.tsv). The network services including
`ldn:u` and `ngc:u` have since been registered. See [local multiplayer](network.md#local-play).

As of the survey of 2026-12-07 (main at `8266fea`), for the services the NPDM allows:

| Service | Interfaces | Commands | `yes` | `indirect` | `open` | Answered | Missing that the game leads to |
|---|---|---|---|---|---|---|---|
| `acc:u0` | 8 | 64 | 25 | 0 | 39 | 13 | 14 |
| `aoc:u` | 4 | 28 | 0 | 1 | 27 | 1 | 0 |
| `appletOE` | 27 | 402 | 169 | 55 | 178 | 50 | 174 |
| `aud:u` | 9 | 83 | 65 | 18 | 0 | 39 | 44 |
| `auddmg:u` | 2 | 19 | 12 | 7 | 0 | 2 | 17 |
| `bsd:u` | 1 | 43 | 16 | 9 | 18 | 0 | 25 |
| `csrng` | 1 | 1 | 1 | 0 | 0 | 0 | 1 |
| `ectx:aw` | 2 | 3 | 2 | 0 | 1 | 0 | 2 |
| `friend:u` | 3 | 110 | 18 | 0 | 92 | 1 | 17 |
| `fsp-srv` | 26 | 288 | 60 | 0 | 228 | 25 | 35 |
| `hid` | 3 | 182 | 29 | 0 | 153 | 34 | 2 |
| `ldn:u` | 3 | 42 | 28 | 0 | 14 | 0 | 28 |
| `ldr:ro` | 1 | 6 | 3 | 0 | 3 | 3 | 0 |
| `lm` | 2 | 5 | 0 | 2 | 3 | 3 | 0 |
| `nfp:user` | 2 | 30 | 25 | 0 | 5 | 0 | 25 |
| `ngc:u` | 1 | 4 | 3 | 0 | 1 | 0 | 3 |
| `nifm:u` | 5 | 100 | 26 | 2 | 72 | 0 | 28 |
| `nsd:u` | 1 | 26 | 2 | 0 | 24 | 0 | 2 |
| `ntc` | 2 | 9 | 3 | 4 | 2 | 0 | 7 |
| `pctl` | 2 | 143 | 0 | 4 | 139 | 3 | 1 |
| `pl:u` | 2 | 13 | 2 | 0 | 11 | 2 | 0 |
| `prepo:u` | 2 | 27 | 1 | 0 | 26 | 0 | 1 |
| `set` | 1 | 13 | 0 | 1 | 12 | 0 | 1 |
| `sfdnsres` | 1 | 16 | 9 | 3 | 4 | 0 | 12 |
| `ssl` | 5 | 91 | 29 | 27 | 35 | 0 | 56 |
| `stpl:u` | 2 | 45 | 24 | 0 | 21 | 0 | 24 |
| `time:u` | 4 | 46 | 12 | 0 | 34 | 3 | 9 |

Fifteen more allowed names have a client in the SDK that nothing the game imports opens (`game` is `no` for all
their 315 commands): `audsmx:u`, `bcat:u`, `caps:su`, `caps:u`, `chat:u`, `htc`, `htc:tenv`, `htcs`, `hwopus`, `imf`,
`irs`, `mii:u`, `nfc:user`, `nim:eca`, `notif:a`.

- Same: 179 of the 2,154 commands are answered, 173 of them with a tested coverage row; the 106 commands that 481
  logged runs reached are all in the table, 105 of them with a caller found by the walk.
- Different: thirteen services that the game's imports open are not registered, so the run ends at the import that
  opens each: `nfp:user` (`nn::nfp::Initialize`), `prepo:u` (`nn::prepo::PlayReport::Save`), `nifm:u`
  (`nn::nifm::Initialize`), `bsd:u` (`nn::socket::Initialize`), `sfdnsres` (`nn::socket::GetAddrInfo` and the C
  resolver names), `ssl` (`nn::ssl::Initialize`), `nsd:u` (`nn::nsd::ResolveEx`, `GetEnvironmentIdentifier`), `ntc`
  (`nn::time::AsyncEnsureNetworkClockAvailabilityTask::Initialize`), `ldn:u` (`nn::ldn::Initialize`), `stpl:u`
  (`nn::streamplay::Initialize` and five more), `ngc:u` (`nn::ngc::ProfanityFilter::Initialize`), `set` (the
  `ProfanityFilter` constructor), `csrng` (`nn::crypto::GenerateCryptographicallyRandomBytes`, `getentropy`,
  `std::random_device`). `ectx:aw` is registered with no command.
- Different: 45 of the SDK's 57 SVCs are within reach of the game's imports and two of those have no handler:
  0x28 `ReturnFromException` (only from `nn::os`'s user exception handler) and 0x80 (from `nvnNativeImageInitialize`
  / `Finalize` and `nn::streamplay::CreateIndividualDisplays`). Runs have reached 34.

## Options

None at run time. The tool's switches are under [How to regenerate](#how-to-regenerate).

## How to test it

- `uv run python -m unittest discover -s tests -p test_surface.py`: the NPDM list, the names, the three message framings, the constant
  before a thunk's branch, the walk and the senders on a made-up module, the runtime's tables and coverage rows as
  host states, a run's report, and the table's check (stale after the runtime gains a command, fresh after
  `--refresh-host`'s rule).
- The gate's step 13 (`--check-host`) on every tree.
- With a game copy, `surface.py --check`: the summary must say that no command a run reached is missing from the
  table. The count of commands with no caller found (`open` among the reached ones) is the measure of the walk's
  recall; it is 1 of 106.
- Not tested by a program: the emulated request shapes against a console. They agree with the layouts this host
  already answers for the 106 reached commands, since those requests are parsed by the runtime's handlers on every
  run.

## Known problems

- `yes` over-counts (see [Blind spots](#blind-spots)): on `fsp-srv` the low slots of `IFileSystemProxy` are marked
  by calls that are `IFile`'s and `IFileSystem`'s, and on `appletOE` the twenty-odd interfaces of `nn::am::service`
  share their slot numbers, so the imports `commands.tsv` names for a command there are often another interface's.
  Where a library has one interface of its own (`nn::ldn`, `nn::nfp`, `nn::friends`' friend service, `nn::nifm`,
  `nn::socket`'s client) the match is exact: `nn::ldn::Scan` is named for command 102, `nn::socket::Bind` for 13.
  The firm facts for a multi-interface service are its row in `services.tsv` (which imports open it) and the list
  of the library's imported names in `imports.tsv`.
- 111 reached senders have no recovered message. Outside the overridden display and GPU libraries they are 44
  functions (audio 11, `nn::sf` 4, `aoc` 4, `hid` 4, `fs` 3, ...), not yet read one by one: each may be a control
  request, a close, or a command sent outside a proxy.
- The reply layouts are not in the table.
- The per-service numbers above are a dated snapshot; `--check-host` prints the live totals.

## Code files

| File | What it holds |
|---|---|
| `tools/survey/surface.py` | The survey: the NPDM list, services and their roots, the walk from the imports, the `game` and `host` columns, the outputs, `--prove-lifted`, the gate's check |
| `tools/survey/sf_code.py` | A module's code as a graph: functions, calls through the PLT, taken addresses, pointer tables, virtual-call slots, the walk |
| `tools/survey/sf_proxies.py` | The proxies and their commands: RTTI names, vtables, thunks, the request builders in Unicorn, message parsing |
| `tools/survey/sf_runtime.py` | What the runtime answers (service registry, command tables, coverage rows) and what runs reached (the end reports of the logs) |
| `tests/test_surface.py` | The tests above |
| `docs/system-surface.tsv` | The table |
