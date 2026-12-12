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
