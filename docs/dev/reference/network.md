# Network services and local multiplayer

## What it is

The network services include `nifm:u` (the connection manager: requests for the internet),
`ntc` (the network clock's time-server task), `bsd:u` (BSD sockets), `sfdnsres` (name resolution) and `ssl` (TLS
contexts and connections). Local Play uses `ldn:u` for room membership. The game exchanges data over real local sockets. No Nintendo server is contacted or imitated, and no TLS library is linked.

## How it works

The game's SDK talks to these services through the same IPC as to every other one (`services.md`). Each service is a
command table in `runtime/sdk/services/`; only the socket calls go to the operating system, through
`runtime/platform/plat_socket.h`.

| Service | Files | What answers |
|---|---|---|
| `nifm:u` | `nifm.c` | local-only foreground requests, see [Internet requests](#internet-requests) |
| `ldn:u` | `ldn.c`, `lan.c/.h` | [Local Play](#local-play) |
| `ngc:u` | `ngc.c` | no installed system word list, version zero and no matches |
| `ntc` | `ntc.c` | the network clock never set: see [Network clock](#network-clock) |
| `bsd:u` | `bsd.c` (the IPC adapter), `bsd_fd.c/.h` (the descriptor table), `bsd_poll.c` (Select, Poll), `bsd_mmsg.c` (RecvMMsg, SendMMsg), `bsd_io.h` | host sockets, loopback and LAN only: [Local sockets](#local-sockets) |
| `sfdnsres` | `sfdnsres.c` | Localhost and numeric IPv4 lookups. Command 1, the private DNS server address query, is open. [Name resolution](#name-resolution) |
| `ssl` | `ssl.c`, `ssl_connection.c`, `ssl_internal.h` | contexts and connections that exist, never a session: [SSL](#ssl) |

### Internet requests

`nifm:u` 4 and 5 (`IStaticService`) give an `IGeneralService`; its command 4 gives an `IRequest`, command 2 an
`IScanRequest`. For a rejected request, `IRequest` 4 `Submit` sets the result to **110-300** and
signals both events of command 2; 1 `GetResult` then answers 110-300; 0 `GetRequestState` is 1 (free, the state a
request enters when its connection is not made: switchbrew); 3 `Cancel` signals the events and clears the result
(a cancelled request has no error). `IRequest` 9, 11 and 14 (profile id, connection confirmation option,
sustainable) keep what they were given and answer success; 21 `GetAppletInfo` writes the error applet's input storages
(AppletId 0xe, mode 0, the result in the error viewer's startup parameter) so the error applet of the console can show
the result. Without an accepted request `IGeneralService` 21 and 22 are false,
5, 10, 12, 15 and 101 (the current profile, remove a profile, the current IP address and configuration) answer 110-300
as a console that has no connection; 6 (`EnumerateNetworkInterfaces`) answers 0 interfaces. `IScanRequest` 0 `Submit`
signals its event and finds no access point; 1 `IsProcessing` is false.

LAN Play submits preset 2 with confirmation option 1. With a local IPv4 interface this request becomes
available (state 3) and signals both events. Commands 21 and 22 track accepted requests. Commands 12 and 15
then supply the IPv4 address and subnet in network byte order with no gateway or DNS. Cancel and close release
the session. An accepted request or a connected Local Play room keeps the simulation running under the menu.
The SDK probes bsd:s and bsd:a before bsd:u. Even on denial, the TIPC reply needs its empty moved handle slot
before the result or the client reads the wrong word and aborts.

A refused request opens the game's error viewer with 110-300. The viewer says why in words
([the error viewer](services.md#the-error-viewer)): `nifm_lan_refused` tells LAN Play's request, refused because no
usable address was found, from one for the online modes.

### Local Play

The user service keeps its own access point or station state and readable event. SetAdvertiseData can precede
CreateNetwork. A host listens on UDP 11452, a station scans from an ephemeral port with two 90 ms windows.
The 32-byte header carries a format identifier, kind, random request token and session. A join carries one
64-byte node and a 32-byte digest. A reply carries a bounded 0x480-byte SDK room. The first node is the host. Addresses in these
records are numeric host order. Payloads from outside the subnet or with invalid sizes, addresses or node
counts are dropped. A worker signals changes even while the guest waits. Half-second updates refresh the
roster and six seconds without a heartbeat removes a peer ([a guest that comes back](#a-guest-that-comes-back)). The game runs its own match sockets on the same
subnet. Loopback instances bind distinct addresses. The game uses SO_REUSEPORT (Winsock SO_REUSEADDR).

This PC protocol is for trusted private networks. It has no link encryption. It never transmits the SDK passphrase
([its digest](#the-rooms-passphrase)). Private rooms are filtered by session. The protocol selector is recorded
but both settings use the same PC packets. Console wireless, internet matchmaking and GameShare are outside
this implementation.

### The room's passphrase

The game gives CreateNetwork and Connect a SecurityConfig: a mode, a length and up to 64 bytes. The library under it
fills both from the room's settings alike (`0x80AA80`, `0x80B180`), and on the console two that differ cannot join. Here
the join carries a SHA-256 of the passphrase with the room's session and the join's token (`ldn_key.c/.h`); the host
makes its own and refuses a join whose digest differs, which the guest's game gets as 203-67. The token changes at each
join, so a digest seen on the network opens nothing later. Someone on the network can still try guesses against one: a
short number is found at once. It keeps out who was not told, not an attacker. Until 2026-12-31 it was not compared.

### A guest that comes back

A guest whose game closed without leaving stays listed until its six seconds pass. A new join from its address used to
be dropped without an answer in that time, and the player read a timeout. Now a valid join with another token (this
build, the right passphrase) removes the old entry and is admitted as any other, so the game sees the leave and the join.

### The build check

A match between PCs is a lockstep: each PC computes all of it, and two builds that differ can drift apart, which the
game only notices later as a communication error. So a Local Play room takes PCs of one version only (`ldn_build.c/.h`).

- JOIN, OFFER and ROSTER carry a 16-byte tag, "MTFv" and the version (`rt_version`, pyproject's), in bytes the
  console's records leave unused. The receiver takes it out before the game sees the record, so the game's own data and
  version field are what they were. A build from before the check sends none and shows as "?".
- The guest compares the host's tag from the search when the player picks the room, and answers the game with the
  results of its own version check: 203-113 when the host is newer, 203-114 when this PC is. The host checks again on
  JOIN and rejects, so an older guest without the check is turned away too.
- Each side tells its player with both versions, over the game: the guest at each try, the host once a room.

It compares the version alone: two development builds of the same version pass, and mods are not compared. LAN Play's
packets are the game's own and carry no tag, so there the check is the player's.

### Ping and stalled steps

`net_match.c/.h` reads what the game itself measures in a match between PCs, for the
[performance monitor](perf-monitor.md#in-a-room): the round trip its transport keeps, and of the last 64 steps how many
waited for the other PC's buttons (the lockstep's mask; its total goes with it). It only reads. The places are the
1.1.1 program's, found by its build id; with another build there is no figure. Outside a match the manager's pointer is
null and that one read is all it costs; with the monitor off not even that is made.

The game answers a ping once a frame, so its figure has a few frames in it: two copies on one PC read 37 to 75 ms, mostly
about 48 (2026-12-30), where the network's own time is nothing. It is the figure the game picks its input delay by.

### Mesh VPNs

ZeroTier gives the PC an adapter with an ordinary subnet: its peers are on-link like a home network's. Tailscale gives
one address of 100.64.0.0/10 with a /32 mask, and on Windows its routes name a next hop, so the peers looked off-link and
were refused. Such an adapter (a /32 in 100.64/10, `plat_mesh_link` in `plat_socket.h`) now counts as a link to that
/10, and only to it, and only when the PC's route to the address leaves by that adapter. On Linux, where the answer comes
from the interfaces, the interface of the default route is left out: a provider's own 100.64/10 (CGNAT) is not a VPN.
Nothing else opened: any other address is refused as before, and the TTL stays 1 (a tunnel is one hop).

- Tailscale carries no broadcast, so the guest names the host with `--lan-peer`. ZeroTier carries it.
- The search for rooms waits 90 ms twice, so past a round trip of about 180 ms the room is not found.
- The largest room packet is 1212 bytes and fits the 1280 of both tunnels.

This was read in the code and in Tailscale's, and tested on the rule alone (`network-mesh`). **No VPN was run**: a match
over one is not confirmed.

### Network clock

`ntc` 0 opens the task service. `StartTask` (0) ends the task at once with **116-1000** (the network time is not
available), signalling the finish event (command 1); `GetResult` (2) gives the task's result; `Cancel` (3) ends it with
**116-1003** (cancelled). Commands 100 and 101 (suspend and resume the automatic correction) are accepted: with no
time server reachable the correction has nothing to do in either state. `time:u`'s network clock stays what
`services.md#the-network-clock` says: never set.

### Local sockets

`bsd:u` is served by the host's own sockets, with one rule above all: **a game socket reaches only this PC and its
local link** (or a [mesh VPN's](#mesh-vpns) peers). A connect, send-to or accept of an address that is not loopback (127/8), the limited broadcast, or a
subnet of one of this PC's own interfaces is refused with ENETUNREACH (101) (`on_link` in the two
`plat_*_socket.c`: on Windows a `GetBestRoute` answer that is a direct, non-default route; on Linux the subnets of the
interfaces that are up), and every socket is made with a TTL of 1 as a second guard. The console without internet
cannot reach a Nintendo host; neither can this one, whatever the PC's connection.

A match sends hundreds of datagrams a second to the same few addresses, so for a send-to the system's answer is kept for
one second for each address (`PlatLinks` in `plat_socket.h`, 16 addresses, `on_link_kept`); a connect or an accept always
asks. The answer kept is the system's own for that address and not a list of subnets, so the rule is the same on
Windows, where it is the routing table's. A network that comes or goes is followed within that second; a datagram sent
in it towards a subnet that has just gone still has a TTL of 1.

| Command | What it does |
|---|---|
| 1, 36 `StartMonitoring`, `RegisterClient` | accepted (the process is the only client); 36 answers client id 0 |
| 2 `Socket` | AF_INET (2) stream (TCP) or datagram (UDP) with the matching or default protocol; other families, types and protocols answer EAFNOSUPPORT (97), ESOCKTNOSUPPORT (94), EPROTONOSUPPORT (93); `SOCK_NONBLOCK` (0x20000000) is kept |
| 8, 9, 10, 11, 24, 25 `Recv`, `RecvFrom`, `Send`, `SendTo`, `Write`, `Read` | blocking sockets wait (the descriptor is polled every 16 ms) and non-blocking ones answer EAGAIN (11); flags `MSG_OOB`, `MSG_PEEK`, `MSG_DONTWAIT` (0x80) and `MSG_NOSIGNAL` (0x20000) are honoured, any other answers EOPNOTSUPP (95) |
| 12, 13, 14, 15, 16, 18, 22 | `Accept`, `Bind`, `Connect`, `GetPeerName`, `GetSockName`, `Listen`, `Shutdown`; a non-blocking connect answers EINPROGRESS (115) and the result is read with `GetSockOpt SO_ERROR` |
| 17, 21, 20 | `GetSockOpt`, `SetSockOpt` (SO_REUSEADDR, SO_REUSEPORT, SO_KEEPALIVE, SO_BROADCAST, SO_SNDBUF, SO_RCVBUF, SO_ERROR, SO_TYPE, TCP_NODELAY; other options ENOPROTOOPT (92)), `Fcntl` (F_GETFL, F_SETFL with O_NONBLOCK 0x800) |
| 5, 6 `Select`, `Poll` | wait on sockets and event counters alike; a closed descriptor polls POLLNVAL (32) |
| 26 `Close` | frees the descriptor; one already closed answers EBADF (9) |
| 29, 30 `RecvMMsg`, `SendMMsg` | the packed form: address, iovecs, ancillary data and the result length inline in one buffer; ancillary data in a send answers EOPNOTSUPP |
| 31 `EventFd` | a counter descriptor that needs no network (`bsd_fd.c`): reads and writes of 8 bytes, semaphore mode, non-blocking, pollable |

The descriptor table (`bsd_fd.c`, 1024 entries, the lowest free number first as on the console) is one for the
process, so a descriptor made on one `bsd:u` session is valid on another; an entry in use by a call survives its
`Close` until the call ends (reference counted).

### Errno

One table (`runtime/platform/plat_socket_errno.h`) turns the host's socket errors into the console's. The console's
errno numbering is Linux's (switchbrew "Sockets services": "the errno macro definitions being in use actually come
from Linux"), so a Linux host passes most values through and a Windows host (`WSAE*`) is translated by the same
table. An error that is not in the table is 5 (EIO). A reply is `{ret, errno}`: `ret` -1 and `errno` the positive
value on failure.

### Name resolution

`sfdnsres` 2 and 10 (`GetHostByName`), 3 and 11 (`GetHostByAddr`), 6 and 12 (`GetAddrInfo`), 7 and 13
(`GetNameInfo`), 4 and 5 (the error strings), 8 and 9 (cancel handles; a lookup completes inside its request, so there is
never anything to cancel) are answered **without any DNS packet**: `localhost` (and `localhost.`) and numeric IPv4
addresses resolve; **any other name fails** with EAI_NONAME (8) for `GetAddrInfo`, "unknown host" for
`GetHostByName`. This is what a console with no internet does with a name, and it keeps the game's lookups off the
PC's resolver. Hints with a family other than IPv4 fail with EAI_FAMILY (5). The answer list is the console's
serialisation (magic 0xBEEFCAFE, big-endian fields, a zero terminator: switchbrew "Sockets services").

Command 1 reads private DNS configuration. Its companion, command 0, sets DNS addresses. Switchbrew names these
`GetDnsAddressPrivateRequest` and `SetDnsAddressesPrivateRequest`. SwIPC gives each a u32 input and one buffer
of unknown element type, an output B buffer for 1 and an input A buffer for 0. Neither source specifies what
the u32 selects, the buffer layout or byte order, the scope and lifetime of the configuration, or the reply
when no server has been configured. The offline lookup policy supplies none of those values.
[Switchbrew, Sockets services](https://switchbrew.org/wiki/Sockets_services#sfdnsres) ·
[SwIPC, IResolver](https://reswitched.github.io/SwIPC/ifaces.html#nn::socket::resolver::IResolver)

For 1.1.1, the saved SDK survey found a command-1 request builder (HIPC type 6, four raw input bytes, one B
buffer). Its `game=yes` marks a matching virtual slot reachable from a game import. Several interfaces can
use that slot. The import list includes `nn::socket::GetAddrInfo`, `nnsocketGetAddrInfo` and its options form,
and has no named private DNS getter or setter. The generated SDK sources were unavailable for tracing the
receiver of that virtual call. Actual use by the game remains unconfirmed.
[Survey method](system-surface.md#which-commands-the-game-can-send) · [SDK survey](../../system-surface.tsv)

### SSL

`ssl` 0 creates a context, 1 counts them, 5 sets the interface version; 4 (`DebugIoctl`) fails as retail does. A
context takes options (0, 1), makes connections (2) and counts them (3), and a connection keeps its socket descriptor,
host name, verify, I/O, session cache and renegotiation modes, options and ALPN list. Creating and destroying them
needs no network and works. **No handshake ever completes**: 8 `DoHandshake`, 9, 10 `Read`, 11 `Write`, 13 `Peek` and
14 `Poll` answer 123-106 (invalid socket) because there is no TLS session to read or write; 12 `Pending` is 0 and
24 `GetVerifyCertErrors` empty.

## What the console does

A console with no configured network: `nifm` refuses requests, the network clock is unset, a lookup of a public name
fails, a connect to a public address is unreachable, and the application sees the error through the error applet. A
console on a LAN with no internet additionally lets sockets talk on the LAN (local wireless play and LAN play use `bsd`
for that). The game's online menu is expected to end in the console's "cannot connect" error; it was not opened for
this change.

## What we do the same and where we differ

| Subject | Same | Different, and why |
|---|---|---|
| Result of a refused request | **110-300**, as the open sources give it | no primary source read: Recompia's `network_internal.h` (GPL-3, a fact only) cites Ryujinx's `Nifm/ResultCode.cs` for it, and the Ryujinx repository can no longer be fetched. The game's own `HandleNetworkRequestErrorResult` (SDK+0x510540, read in the lifted code) returns true only for a result equal to 110-190, so with 110-300 the game takes its generic failure path; whether the console answers 110-190 in this situation is **not known**. 110-300 is kept because it is the one code the sources name for "no connection" |
| Network clock results | 116-1000 (not available), 116-1003 (cancelled) | the same single secondary source (Ryujinx's `Time/ResultCode.cs` through Recompia) |
| SSL results | 123-106 (invalid socket), 123-126 (invalid option) | same secondary source (`Ssl/ResultCode.cs`). **Every other ssl failure here uses these two**, as the nearest documented code, rather than an invented number; the console's result for a handshake on an unconnected socket is not known |
| `EnumerateNetworkInterfaces` | | answers 0 interfaces; a console without a connection may still list its wireless adapter: **not verified** |
| `GetAppletInfo` storages | the layout of switchbrew (AppletId, mode, out_size, `{s32 size, data}` array ending with -1) | the content of the three storages is the error viewer's startup parameter as the SDK's own reader consumes it; not compared with a console |
| Sockets | Linux errno numbers, the descriptor numbers lowest first, the packed MMsg form | a host socket does the work (`SOCK_NONBLOCK` is always set on the host and blocking is done by polling every 16 ms); the transfer memory and buffer configuration of `RegisterClient` are not needed and ignored |
| Reach | loopback and LAN | an address beyond the local link is refused with ENETUNREACH on every PC, connected or not (the console without internet does the same) |
| Windows UDP | | Winsock's "connection reset" on a UDP socket after an ICMP port-unreachable is turned off (`SIO_UDP_CONNRESET`): a console's UDP socket does not report it |

## Options

`--lan-ip` selects the adapter and `--lan-peer` selects the discovery destination. Both default to auto.
On auto the adapter is the one the PC's default route leaves by (a datagram socket connected to an address of nobody's
asks the routing table; no packet leaves), so a virtual machine's or a VPN's adapter beside it is not taken; with no
default route, one with a gateway, else the first.
See [Multiplayer](../../user/multiplayer.md).

Windows drops the first packets of a stranger to a program it has no rule for, without a word on the other PC. The setup
program can make that rule: [the firewall rule](setup-program.md#the-firewall-rule).

## How to test it

`build/bin/avx2/mtf-recomp-selftest.exe --selftest=network-nifm` and the other `network-*` tests of
`runtime/tests/test_network.c` (the gate runs them; they need no game):

| Test | Checks |
|---|---|
| `network-ldn` | host and station through IPC on separate loopback addresses, scan filters, advertisements, version, rejection, passphrase, join, a second join from one address, change history and leave |
| `network-builds` | a room of another version, of an older one and of a build without the tag: the guest's 203-113 and 203-114, the host's rejection, the notice told once, the tag gone from what the game reads |
| `network-mesh` | which addresses and masks count as a mesh VPN's adapter, and the link it gives |
| `network-match` | ping and stalled steps read from a made-up program image: each transport, no match, no ping yet |
| `network-lan` | foreground request, current IP, cancellation, off-subnet refusal and name checks |
| `network-nifm` | a request submitted ends in 110-300, signals its event and reports state 1; `GetResult`, `Cancel`, `GetAppletInfo`; the general service's false answers and 110-300 answers; a scan request signals and finds nothing; the event outlives the request object |
| `network-ntc` | the task ends 116-1000 and signals; `Cancel` gives 116-1003; the correction commands |
| `network-sockets` | a UDP datagram goes from one loopback socket to another; an off-link send answers 101; `Close` twice answers EBADF; an event-fd counter wakes a poll |
| `network-descriptors` | the descriptor table (bad and closed descriptors, the lowest number reused), errno translation (EADDRINUSE, ENOPROTOOPT, ENETUNREACH, ECONNREFUSED), TCP over loopback with `Accept`, `Send`, `Recv`, `Shutdown`, `Select` and `Poll` |
| `network-links` | the kept on-link answers: used while young, replaced by a newer one, the oldest making room |
| `network-resolver` | `GetAddrInfo("localhost")` in both forms; a public name fails with EAI_NONAME |
| `network-ssl` | a context and a connection created, counted and destroyed; the handshake fails with 123-106 |

### Two copies on one PC

Each copy has its own loopback address, save folder and settings folder:

```
mtf-recomp --lan-ip 127.0.0.2 --lan-peer 127.0.0.3 --pad-script docs/dev/game/routes/local-play-host-vk.txt --save-dir A ...
mtf-recomp --lan-ip 127.0.0.3 --lan-peer 127.0.0.2 --pad-script docs/dev/game/routes/local-play-guest-vk.txt --save-dir B ...
```

Played this way on 2026-12-22 (i9-11900K, RTX 5080, 7c6b4e4 with the fix of the step rate): Local Play and LAN Play from
the room to a point won, the same score on both sides; the guest closed in the middle of the match: the host shows the
game's "communication error" and goes back to its menu. Not tested: two PCs, three or four players, two on one PC in a
room, special matches, a network that loses packets.

Played again on 2026-12-30 with the build check: the room, the match and a point won, and the ping row over it.

## Known problems

- Private DNS commands 0 and 1 have no handler, so a call to either is the fatal unknown-command error (exit 79,
  [services](services.md)), never a made-up answer. Both sources name the commands and give only types, no
  semantics, so nothing can be implemented without guessing. To implement and test them, establish the selector,
  record format, sharing across sessions, and console results for an unset address, an invalid selector and a short buffer.
  A client call trace can establish the argument use. A console set/get round trip and a read before the first set
  can establish the stored values and failure replies.

- The result codes above rest on one secondary source; see the table. A run against a console would settle them.
- `RegisterClient` accepts any configuration; a game that reads its transfer-memory size back is not served.
- Windows `GetBestRoute` is used to decide "on a local link"; a VPN adapter with a narrower direct route counts as a
  local link.
- The build check and the ping were not seen between two real PCs, nor over a VPN.
- No TLS: a game that needs a TLS session to a LAN server cannot have one.

## Code files

`runtime/sdk/services/nifm.c`, `ldn.c`, `ldn_build.c/.h`, `ldn_key.c/.h`, `net_match.c/.h`, `lan.c/.h`, `ngc.c`, `ntc.c`, `bsd.c`, `bsd_fd.c/.h`, `bsd_io.h`, `bsd_poll.c`, `bsd_mmsg.c`, `sfdnsres.c`,
`ssl.c`, `ssl_connection.c`, `ssl_internal.h`; `runtime/platform/plat_socket.h`, `plat_socket_errno.h`,
`win32/plat_win32_socket.c`, `linux/plat_linux_socket.c`; `runtime/core/kernel/kern_object.c` (`kern_handle_pair`);
`runtime/tests/test_network.c`. Research: `docs/research/network-base.md`.
