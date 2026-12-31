# Network base services (batch E, stage 1)

What was read for `nifm:u`, `ntc`, `bsd:u`, `sfdnsres` and `ssl` (`docs/dev/reference/network.md`), where, and what
came of it. Nothing was copied from any project: every file of this change is written for mtf-recomp-v2.

| Source | Commit, licence | Read for | Used how |
|---|---|---|---|
| switchbrew: Network Interface services, Sockets services, NIM services (the `ntc` tables), SSL services | wiki, fetched 2026-12-12 | command ids and names of every interface; IRequest states (1 = free after a failed connection); GetAppletInfo outputs (AppletId, LibraryAppletMode, out_size and the `{s32 size, data}` array ending in -1); the errno macros "come from Linux"; GetAddrInfo's serialisation (0xBEEFCAFE) | the command tables, the layouts, the errno numbering |
| this game's SDK, read in the lifted C | local, never in git | `nn::nifm::HandleNetworkRequestErrorResult` (SDK+0x510540) returns true only for a result whose module is 110 and description is 190 (`(result & 0x3fffff) == 0x17c6e`); the request shapes of `docs/system-surface.tsv` | decides what is **not** known about 110-300 (see the reference page) |
| Recompia `runtime/src/services/network_internal.h` | 07045a3f, GPL-3: facts only, no code | the result values it names for an unconnected console: 110-300, 116-1000, 116-1003, 123-106, 123-126, each with the comment that it comes from Ryujinx's `ResultCode.cs` of Nifm, Time and Ssl | the five numbers only; its code was not read beyond that header and none of it resembles ours (C++ tables, different structure) |
| Ryujinx `Nifm`, `Time`, `Ssl` `ResultCode.cs` (MIT) | not fetched: the repository's raw files answered 404 on 2026-12-12 | the primary source of the numbers above | **unverified**; stated in the reference page |
| nxnative | d7a32c04, MIT, but by the task's rule facts only | the observations that the game's sockets run on the host's own, that an `EventFd` needs no network, that UDP loopback works offline and that creating an ssl context needs no network | the shape of stage 1 and the tests' choices |
| totk-pc-recomp, mkw-recomp (MIT) | the project's references under `build/reference/` | whether either implements these services (they do not: no `bsd`, `nifm`, `ssl` or `sfdnsres` code was found to port) | nothing taken, so no row in `THIRD_PARTY_NOTICES.md` |

## What stayed open

- The console's own result for a refused request, for a handshake on an unconnected socket and for a failed
  `EnumerateNetworkInterfaces`: the sources give 110-300 for "no connection" and no more.
- The content of the three input storages `GetAppletInfo` writes: layout from switchbrew, values from what the SDK's
  reader consumes.

## Local sessions, 2026-12-21

| Source | Revision and licence | Observation |
|---|---|---|
| MarioTennisFeverRecomp, `ov_ldn.c`, `ov_net.c` and `ov_socket.c` | cf470a7a, MIT, facts only | Local Play can use the guest socket stack without an accepted NIFM request. The older implementation used virtual addresses and SDK overrides. |
| MarioKart8DeluxeRecomp, `runtime/ov_ldn.c` and `tests/ldn_check.py` | 1c2f403d, GPL-3.0-or-later, facts only | Real IPv4 addresses in room nodes and two peers on separate loopback addresses. The PC protocol here is independent of that project's wire format. |
| mkw-recomp-src and OrbitalsRecomp | d8d47c8e and f522f861, MIT | No matching local room service to reuse. |
| Longshot | da6bec94, GPL, facts only | No room implementation used here. |
| [libnx](https://github.com/switchbrew/libnx/tree/846b36ed45ee65afaafc683edc77cb115b58c689/nx/source/services) and corresponding headers | 846b36ed, ISC, API facts only | LDN command inputs, state numbers, network info offsets and filter flags. NIFM state 3 and the 22-byte IPv4 settings reply. |
| [NGC](https://switchbrew.org/wiki/NGC_services) and [error viewer](https://switchbrew.org/wiki/Error_Applet) | Switchbrew wiki, accessed 2026-12-21 | Name check command names and error viewer input. |
| Local SDK and two isolated application profiles | 1.1.1, local only | The availability check maps an account result to false, and the SM client reads its result after the move handle even on denial. LAN submits preset 2 with confirmation 1. Local Play sets the advertisement before creating a network. |

No reference code was incorporated. See [Local Play](../dev/reference/network.md#local-play).

## Playing together, 2026-12-30

| Source | Revision and licence | Observation |
|---|---|---|
| [Mario-Tennis-Fever-Together](https://github.com/sinedgiveaways/Mario-Tennis-Fever-Together) | 4ff4e8a6, GPL-3.0: ideas only, no code | That a room should refuse another version with a clear text, a firewall rule offered by the installer (theirs: any protocol, public networks too; ours is narrower), a visible ping, a word to the player about the online modes. |
| [Tailscale](https://github.com/tailscale/tailscale) `ifconfig_windows.go` | read 2026-12-30, BSD-3-Clause, facts only | The Windows adapter has a /32 and its routes a next hop, so `GetBestRoute` calls them indirect. |
| this game's program, read in the lifted C | 1.1.1, local, never in git | Where the lockstep keeps the ping, the mask of the last 64 steps and the total; what the game does when `nn::streamplay::Initialize` fails. |

No reference code was incorporated. See [Mesh VPNs](../dev/reference/network.md#mesh-vpns) and
[The build check](../dev/reference/network.md#the-build-check).
