# 0004. System services are implemented at the IPC boundary

Status: accepted for the runtime (phase 3, 2026-12-06). **Proposes a change to `ARCHITECTURE.md`** (section 3, the
`sdk` row; section 4, the "SDK service" seam), not yet made there: see "Change proposed".

## Question

On the console, the SDK talks to system services (fs, applet manager, time, ro...) in other processes through IPC:
`svcConnectToNamedPort("sm:")`, `svcSendSyncRequest` on a session, HIPC messages framed as CMIF or TIPC. Where does
the PC answer?

## Options weighed

1. **At the IPC boundary.** The SDK's client code runs lifted (decision 0003) and sends real messages; the host
   implements the services: `sm` hands out sessions, each service decodes its commands (id, arguments, buffers,
   handles) and answers what the console answers. One file per service, one table row per command.
2. **By SDK function name (mkw-recomp, nxnative).** Every SDK function that would talk to a service is replaced by a
   host function. The SDK's own client code (session pools, domains, retries, result conversion) never runs.

## Choice

Option 1. Reasons:

- **Fidelity.** The client-side logic stays Nintendo's: the boot exercised domain conversion, `CloneCurrentObject`
  on a domain session, pointer-buffer queries, process-id sends and copy handles exactly as the SDK does them. Two of
  those (a clone must share the domain; control replies carry move handles) were bugs found only because the real
  client ran.
- **A smaller surface.** The boot reached 44 commands in 8 services; the same path crosses 60 SDK functions by name,
  and those would each need a host replacement.
- **Measurable coverage.** Every service and command reached is logged once and counted in the run's report
  (`ipc report`), so "what does the game ask of the system" is a list with ids, not a guess.
- **An unknown command is a fatal error naming the service, interface and command id** with the message's size,
  handles and buffers, then the guest caller's frames; a service that is opened but whose commands are not written yet
  opens like the console's and fails the same way on its first command.

## Change proposed to ARCHITECTURE.md

- Section 3, the row `sdk audio input net — the console's services, by function name` becomes
  `sdk audio input net — the console's system services, answered at the IPC boundary (sm, one file per service)`.
- Section 4, the seam `SDK service | registry of {symbol, host function, state, test} | one file per service` becomes
  two seams: `System service | IpcInterface (command id -> handler), registered by service name with sm | one file
  per service` and `SDK override | registry of {symbol, host function, reason, test} | only where lifted code cannot
  run (decision 0003)`.
- Section 5, "A name with neither is a boot error naming the symbol" becomes "a name no module defines is bound to a
  trap that names it when called; the boot logs each such name": the console's rtld binds lazily, so such an import
  fails only when called, and `main` imports `Abort()` which no module defines and which the boot never calls.
- Section 3 also lacks `app` above `ui`: the composition root (`runtime/app`: options, log, watchdog, CPU check,
  self-tests or boot), the one folder that includes every layer.

## Revisit if

- a service's answers depend on state outside the process that the host cannot hold (then that service is a host
  adapter over a PC facility, still at the IPC boundary);
- the per-request cost shows on the frame's path (a request is served on the caller's host thread; the boot's 74
  requests take well under a millisecond in total).

Code: `runtime/sdk/ipc/ipc.c`, `runtime/sdk/services/`, `runtime/core/kernel/kern_ipc.c`.
Reference: `docs/dev/reference/services.md`.

## Later facts

- 2026-12-07 (phase 4): `Abort()` above is `Abort_()` (`_Z6Abort_v`): the game's NRO defines it (its only export), and
  `main` calls it after `nn::ro::LoadModule`; it is the game's entry, bound lazily once the NRO is loaded
  (`docs/dev/reference/nro-module.md#the-hosts-rtld`). The boot to the first graphics call reaches 65 commands in 9
  services, all at the IPC boundary.
